/*
 * Copyright (C) 2020 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "cuttlefish/host/frontend/webrtc/audio_handler.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <set>
#include <tuple>

#include "absl/log/check.h"
#include "absl/log/log.h"

#include <rtc_base/time_utils.h>

#include "cuttlefish/host/frontend/webrtc/audio_mixer.h"
#include "cuttlefish/host/frontend/webrtc/audio_tap.h"
#include "cuttlefish/host/frontend/webrtc/pcm_volume.h"

namespace cuttlefish {
namespace {

const virtio_snd_jack_info JACKS[] = {};
constexpr uint32_t NUM_JACKS = sizeof(JACKS) / sizeof(JACKS[0]);
constexpr uint32_t kMaxPcmDeviceId = 64;
constexpr uint32_t kMaxSubstreamsPerDevice = 64;

uint32_t ResolvePcmDeviceId(const AudioStreamSettings& settings) {
  return settings.pcm_device_id.value_or(settings.id);
}

inline AudioStreamDirection ToVirtioDirection(
    AudioStreamSettings::Direction direction) {
  static const std::unordered_map<AudioStreamSettings::Direction,
                                  AudioStreamDirection>
      kDirectionMap = {
          {AudioStreamSettings::Direction::Capture,
           AudioStreamDirection::VIRTIO_SND_D_INPUT},
          {AudioStreamSettings::Direction::Playback,
           AudioStreamDirection::VIRTIO_SND_D_OUTPUT},
      };
  return kDirectionMap.at(direction);
}

virtio_snd_chmap_info GetVirtioSndChmapInfo(
    const AudioStreamSettings& settings) {
  const static std::unordered_map<AudioChannelsLayout, std::vector<uint8_t>>
      kChannelPositions = {
          {AudioChannelsLayout::Mono, {AudioChannelMap::VIRTIO_SND_CHMAP_MONO}},
          {AudioChannelsLayout::Stereo,
           {AudioChannelMap::VIRTIO_SND_CHMAP_FL,
            AudioChannelMap::VIRTIO_SND_CHMAP_FR}},
          {AudioChannelsLayout::Surround51,
           {AudioChannelMap::VIRTIO_SND_CHMAP_FL,
            AudioChannelMap::VIRTIO_SND_CHMAP_FR,
            AudioChannelMap::VIRTIO_SND_CHMAP_FC,
            AudioChannelMap::VIRTIO_SND_CHMAP_LFE,
            AudioChannelMap::VIRTIO_SND_CHMAP_RL,
            AudioChannelMap::VIRTIO_SND_CHMAP_RR}},
      };
  CHECK(kChannelPositions.count(settings.channels_layout));
  virtio_snd_chmap_info info = {
      .hdr =
          {
              .hda_fn_nid = Le32(ResolvePcmDeviceId(settings)),
          },
      .direction = static_cast<uint8_t>(ToVirtioDirection(settings.direction)),
      .channels = GetChannelsCount(settings.channels_layout),
  };
  const auto& pos = kChannelPositions.at(settings.channels_layout);
  std::copy(pos.cbegin(), pos.cend(), info.positions);
  return info;
}

constexpr const char* GetDirectionString(
    AudioStreamSettings::Direction direction) {
  switch (direction) {
    case AudioStreamSettings::Direction::Capture:
      return "Capture";
    case AudioStreamSettings::Direction::Playback:
      return "Playback";
  }
}

struct IntegerRange {
  uint32_t min = 0;
  uint32_t max = 0;
  uint32_t step = 0;
};

constexpr int32_t kFadeBalanceMin = -100;
constexpr int32_t kFadeBalanceMax = 100;
constexpr IntegerRange kFadeBalanceRange = {
    .min = static_cast<uint32_t>(kFadeBalanceMin),
    .max = static_cast<uint32_t>(kFadeBalanceMax),
    .step = 1};

virtio_snd_ctl_info GetVirtioCtlInfo(
    const char* control_name, AudioControlRole role, AudioControlType type,
    const IntegerRange& range, AudioStreamSettings::Direction stream_direction,
    uint32_t card_id, uint32_t device_id, uint32_t ctl_id) {
  virtio_snd_ctl_info info = {
      .hdr = {.hda_fn_nid = Le32(ctl_id)},
      .role = Le32(static_cast<uint8_t>(role)),
      .type = Le32(static_cast<uint8_t>(type)),
      .access = Le32((1 << AudioControlAccess::VIRTIO_SND_CTL_ACCESS_READ) |
                     (1 << AudioControlAccess::VIRTIO_SND_CTL_ACCESS_WRITE)),
      .count = Le32(1),
      .index = Le32(0),
      .name = {},
      .value = {.integer = {
                    .min = Le32(range.min),
                    .max = Le32(range.max),
                    .step = Le32(range.step),
                }}};
  std::format_to_n(info.name, sizeof(info.name) - 1, "Master {} {} (C{}D{})",
                   GetDirectionString(stream_direction), control_name, card_id,
                   device_id);
  return info;
}

virtio_snd_ctl_info GetVirtioCtlInfoVolume(
    const AudioStreamSettings::VolumeControl& settings,
    AudioStreamSettings::Direction stream_direction, uint32_t card_id,
    uint32_t device_id, uint32_t ctl_id, bool standard_alsa_names) {
  virtio_snd_ctl_info info = GetVirtioCtlInfo(
      "Volume", AudioControlRole::VIRTIO_SND_CTL_ROLE_VOLUME,
      AudioControlType::VIRTIO_SND_CTL_TYPE_INTEGER,
      {.min = settings.min, .max = settings.max, .step = settings.step},
      stream_direction, card_id, device_id, ctl_id);
  if (standard_alsa_names) {
    std::memset(info.name, 0, sizeof(info.name));
    const char* const name =
        stream_direction == AudioStreamSettings::Direction::Playback
            ? "Master Playback Volume"
            : "Capture Volume";
    std::format_to_n(info.name, sizeof(info.name) - 1, "{}", name);
  }
  return info;
}

virtio_snd_ctl_info GetVirtioCtlInfoMute(
    AudioStreamSettings::Direction stream_direction, uint32_t card_id,
    uint32_t device_id, uint32_t ctl_id, bool standard_alsa_names) {
  virtio_snd_ctl_info info =
      GetVirtioCtlInfo("Mute", AudioControlRole::VIRTIO_SND_CTL_ROLE_MUTE,
                       AudioControlType::VIRTIO_SND_CTL_TYPE_BOOLEAN, {},
                       stream_direction, card_id, device_id, ctl_id);
  if (standard_alsa_names) {
    std::memset(info.name, 0, sizeof(info.name));
    const char* const name =
        stream_direction == AudioStreamSettings::Direction::Playback
            ? "Master Playback Switch"
            : "Capture Switch";
    std::format_to_n(info.name, sizeof(info.name) - 1, "{}", name);
  }
  return info;
}

virtio_snd_ctl_info GetVirtioCtlInfoDuck(
    AudioStreamSettings::Direction stream_direction, uint32_t card_id,
    uint32_t device_id, uint32_t ctl_id) {
  return GetVirtioCtlInfo("Duck",
                          AudioControlRole::VIRTIO_SND_CTL_ROLE_UNDEFINED,
                          AudioControlType::VIRTIO_SND_CTL_TYPE_BOOLEAN, {},
                          stream_direction, card_id, device_id, ctl_id);
}

virtio_snd_ctl_info GetVirtioCtlInfoFade(
    AudioStreamSettings::Direction stream_direction, uint32_t card_id,
    uint32_t device_id, uint32_t ctl_id) {
  return GetVirtioCtlInfo("Fade", AudioControlRole::VIRTIO_SND_CTL_ROLE_VOLUME,
                          AudioControlType::VIRTIO_SND_CTL_TYPE_INTEGER,
                          kFadeBalanceRange, stream_direction, card_id,
                          device_id, ctl_id);
}

virtio_snd_ctl_info GetVirtioCtlInfoBalance(
    AudioStreamSettings::Direction stream_direction, uint32_t card_id,
    uint32_t device_id, uint32_t ctl_id) {
  return GetVirtioCtlInfo(
      "Balance", AudioControlRole::VIRTIO_SND_CTL_ROLE_VOLUME,
      AudioControlType::VIRTIO_SND_CTL_TYPE_INTEGER, kFadeBalanceRange,
      stream_direction, card_id, device_id, ctl_id);
}

virtio_snd_pcm_info GetVirtioSndPcmInfo(const AudioStreamSettings& settings) {
  return {
      .hdr =
          {
              .hda_fn_nid = Le32(ResolvePcmDeviceId(settings)),
          },
      .features = Le32(0),
      // webrtc's api is quite primitive and doesn't allow for many different
      // formats: It only takes the bits_per_sample as a parameter and assumes
      // the underlying format to be one of the following:
      .formats = Le64((((uint64_t)1)
                       << (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S8) |
                      (((uint64_t)1)
                       << (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16) |
                      (((uint64_t)1)
                       << (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S24) |
                      (((uint64_t)1)
                       << (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S32)),
      .rates = Le64((((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_5512) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_8000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_11025) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_16000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_22050) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_32000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_44100) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_48000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_64000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_88200) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_96000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_176400) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_192000) |
                    (((uint64_t)1)
                     << (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_384000)),
      .direction = static_cast<uint8_t>(ToVirtioDirection(settings.direction)),
      .channels_min = 1,
      .channels_max = GetChannelsCount(settings.channels_layout),
  };
}

int BitsPerSample(uint8_t virtio_format) {
  switch (virtio_format) {
    /* analog formats (width / physical width) */
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_IMA_ADPCM:
      /*  4 /  4 bits */
      return 4;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_MU_LAW:
      /*  8 /  8 bits */
      return 8;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_A_LAW:
      /*  8 /  8 bits */
      return 8;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S8:
      /*  8 /  8 bits */
      return 8;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U8:
      /*  8 /  8 bits */
      return 8;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16:
      /* 16 / 16 bits */
      return 16;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U16:
      /* 16 / 16 bits */
      return 16;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S18_3:
      /* 18 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U18_3:
      /* 18 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S20_3:
      /* 20 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U20_3:
      /* 20 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S24_3:
      /* 24 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U24_3:
      /* 24 / 24 bits */
      return 24;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S20:
      /* 20 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U20:
      /* 20 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S24:
      /* 24 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U24:
      /* 24 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_S32:
      /* 32 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_U32:
      /* 32 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_FLOAT:
      /* 32 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_FLOAT64:
      /* 64 / 64 bits */
      return 64;
    /* digital formats (width / physical width) */
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_DSD_U8:
      /*  8 /  8 bits */
      return 8;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_DSD_U16:
      /* 16 / 16 bits */
      return 16;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_DSD_U32:
      /* 32 / 32 bits */
      return 32;
    case (uint8_t)AudioStreamFormat::VIRTIO_SND_PCM_FMT_IEC958_SUBFRAME:
      /* 32 / 32 bits */
      return 32;
    default:
      LOG(ERROR) << "Unknown virtio-snd audio format: " << virtio_format;
      return -1;
  }
}

int SampleRate(uint8_t virtio_rate) {
  switch (virtio_rate) {
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_5512:
      return 5512;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_8000:
      return 8000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_11025:
      return 11025;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_16000:
      return 16000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_22050:
      return 22050;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_32000:
      return 32000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_44100:
      return 44100;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_48000:
      return 48000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_64000:
      return 64000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_88200:
      return 88200;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_96000:
      return 96000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_176400:
      return 176400;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_192000:
      return 192000;
    case (uint8_t)AudioStreamRate::VIRTIO_SND_PCM_RATE_384000:
      return 384000;
    default:
      LOG(ERROR) << "Unknown virtio-snd sample rate: " << virtio_rate;
      return -1;
  }
}

}  // namespace

AudioHandler::AudioHandler(
    std::unique_ptr<AudioServer> audio_server,
    std::shared_ptr<webrtc_streaming::AudioSink> audio_sink,
    std::shared_ptr<webrtc_streaming::AudioSource> audio_source,
    const std::vector<AudioStreamSettings>& stream_settings,
    const AudioMixerSettings& mixer_settings, std::string tap_dir)
    : AudioHandler(std::move(audio_server), std::move(audio_sink),
                   std::move(audio_source), nullptr, stream_settings,
                   mixer_settings, std::move(tap_dir)) {}

AudioHandler::AudioHandler(
    std::unique_ptr<AudioServer> audio_server,
    std::shared_ptr<webrtc_streaming::AudioSink> audio_sink,
    std::shared_ptr<webrtc_streaming::AudioSource> audio_source,
    std::shared_ptr<webrtc_streaming::AudioSource> virtual_tuner_source,
    const std::vector<AudioStreamSettings>& stream_settings,
    const AudioMixerSettings& mixer_settings, std::string tap_dir)
    : audio_server_(std::move(audio_server)),
      audio_mixer_(
          std::make_unique<AudioMixer>(std::move(audio_sink), mixer_settings)),
      audio_tap_(tap_dir.empty()
                     ? nullptr
                     : std::make_unique<AudioTap>(std::move(tap_dir))) {
  std::vector<AudioStreamSettings> sorted_settings = stream_settings;
  std::stable_sort(
      sorted_settings.begin(), sorted_settings.end(),
      [](const AudioStreamSettings& a, const AudioStreamSettings& b) {
        return a.direction == AudioStreamSettings::Direction::Capture &&
               b.direction == AudioStreamSettings::Direction::Playback;
      });

  struct ExpandedEntry {
    const AudioStreamSettings* settings;
    std::vector<size_t> stream_ids;
  };
  std::vector<ExpandedEntry> expanded;
  expanded.reserve(sorted_settings.size());
  std::vector<size_t> all_capture_stream_ids;
  std::vector<size_t> all_playback_stream_ids;

  // Linux sound/virtio/virtio_chmap.c attaches channel maps per unique
  // (hda_fn_nid, direction) PCM device rather than per substream.
  std::set<
      std::tuple<uint32_t, AudioStreamSettings::Direction, AudioChannelsLayout>>
      seen_chmaps;

  for (const AudioStreamSettings& settings : sorted_settings) {
    CHECK_GT(settings.substreams_count, 0u)
        << "substreams_count must be positive";
    CHECK_LE(settings.substreams_count, kMaxSubstreamsPerDevice)
        << "substreams_count exceeds maximum (" << kMaxSubstreamsPerDevice
        << ")";
    const uint32_t pcm_dev_id = ResolvePcmDeviceId(settings);
    CHECK_LE(pcm_dev_id, kMaxPcmDeviceId)
        << "pcm_device_id exceeds maximum (" << kMaxPcmDeviceId << ")";
    if (settings.virtual_tuner) {
      CHECK(settings.direction == AudioStreamSettings::Direction::Capture)
          << "The virtual tuner stream must be a capture stream";
      CHECK_EQ(settings.substreams_count, 1u)
          << "The virtual tuner stream supports only a single substream";
      CHECK(virtual_tuner_source != nullptr)
          << "A stream is marked virtual_tuner, but no virtual tuner source "
             "was given";
    }
    ExpandedEntry entry{.settings = &settings};
    entry.stream_ids.reserve(settings.substreams_count);
    for (uint32_t sub = 0; sub < settings.substreams_count; ++sub) {
      const size_t stream_id = streams_.size();
      streams_.push_back(GetVirtioSndPcmInfo(settings));
      entry.stream_ids.push_back(stream_id);
      if (settings.virtual_tuner) {
        capture_sources_.push_back(virtual_tuner_source);
      } else if (settings.direction ==
                 AudioStreamSettings::Direction::Capture) {
        // Non-tuner capture substreams share the single WebRTC AudioSource;
        // concurrent live WebRTC captures split data from that source (while
        // headless AudioTap injection tracks per-stream offsets independently).
        capture_sources_.push_back(audio_source);
        all_capture_stream_ids.push_back(stream_id);
      } else {
        capture_sources_.push_back(nullptr);
        all_playback_stream_ids.push_back(stream_id);
      }
    }
    if (seen_chmaps
            .emplace(pcm_dev_id, settings.direction, settings.channels_layout)
            .second) {
      chmaps_.push_back(GetVirtioSndChmapInfo(settings));
    }
    expanded.push_back(std::move(entry));
  }

  stream_descs_ = std::vector<StreamDesc>(streams_.size());
  for (const ExpandedEntry& entry : expanded) {
    const AudioStreamSettings& settings = *entry.settings;
    const uint32_t pcm_dev_id = ResolvePcmDeviceId(settings);
    for (const size_t sid : entry.stream_ids) {
      stream_descs_[sid].pcm_device_id = pcm_dev_id;
      stream_descs_[sid].is_virtual_tuner = settings.virtual_tuner;
    }
  }

  constexpr uint32_t kCardId = 0;  // As of now only one card is supported
  bool seen_standard_playback = false;
  bool seen_standard_capture = false;
  std::vector<bool> has_mute_owner(streams_.size(), false);
  std::vector<bool> has_volume_owner(streams_.size(), false);
  for (const ExpandedEntry& entry : expanded) {
    const AudioStreamSettings& settings = *entry.settings;
    if (settings.standard_alsa_names) {
      bool& seen =
          settings.direction == AudioStreamSettings::Direction::Playback
              ? seen_standard_playback
              : seen_standard_capture;
      CHECK(!seen) << "At most one stream per direction may set "
                      "standard_alsa_names=true (duplicate ALSA kctl names).";
      seen = true;
    }
    const uint32_t pcm_dev_id = ResolvePcmDeviceId(settings);
    const std::vector<size_t>& target_stream_ids =
        settings.standard_alsa_names
            ? (settings.direction == AudioStreamSettings::Direction::Playback
                   ? all_playback_stream_ids
                   : all_capture_stream_ids)
            : entry.stream_ids;
    if (settings.has_mute_control && !target_stream_ids.empty()) {
      for (const size_t sid : target_stream_ids) {
        CHECK(!has_mute_owner[sid])
            << "Stream " << sid
            << " has conflicting mute controls (cannot combine "
               "standard_alsa_names with per-stream mute controls)";
        has_mute_owner[sid] = true;
      }
      controls_.push_back(GetVirtioCtlInfoMute(settings.direction, kCardId,
                                               pcm_dev_id, controls_.size(),
                                               settings.standard_alsa_names));
      controls_to_streams_map_.push_back(ControlDesc{
          .type = ControlDesc::Type::Mute,
          .alsa_switch_polarity = settings.standard_alsa_names,
          .stream_ids = target_stream_ids,
      });
    }
    if (settings.master_volume_control.has_value() &&
        !target_stream_ids.empty()) {
      const AudioStreamSettings::VolumeControl& control =
          settings.master_volume_control.value();
      CHECK(control.max > control.min)
          << "Volume control 'min' value must be lower than 'max'.";
      CHECK((control.max - control.min) % control.step == 0)
          << "Volume control 'step' value must divide the total volume range "
             "evenly.";
      for (const size_t sid : target_stream_ids) {
        CHECK(!has_volume_owner[sid])
            << "Stream " << sid
            << " has conflicting volume controls (cannot combine "
               "standard_alsa_names with per-stream volume controls)";
        has_volume_owner[sid] = true;
        stream_descs_[sid].volume = {
            .min = control.min,
            .max = control.max,
            .current = control.max,
        };
      }
      controls_.push_back(GetVirtioCtlInfoVolume(
          control, settings.direction, kCardId, pcm_dev_id, controls_.size(),
          settings.standard_alsa_names));
      controls_to_streams_map_.push_back(ControlDesc{
          .type = ControlDesc::Type::Volume,
          .stream_ids = target_stream_ids,
      });
    }
    if (settings.has_duck_control) {
      controls_.push_back(GetVirtioCtlInfoDuck(settings.direction, kCardId,
                                               pcm_dev_id, controls_.size()));
      controls_to_streams_map_.push_back(ControlDesc{
          .type = ControlDesc::Type::Duck,
          .stream_ids = entry.stream_ids,
      });
    }
    if (settings.has_fade_balance_control) {
      controls_.push_back(GetVirtioCtlInfoFade(settings.direction, kCardId,
                                               pcm_dev_id, controls_.size()));
      controls_to_streams_map_.push_back(ControlDesc{
          .type = ControlDesc::Type::Fade,
          .stream_ids = entry.stream_ids,
      });
      controls_.push_back(GetVirtioCtlInfoBalance(
          settings.direction, kCardId, pcm_dev_id, controls_.size()));
      controls_to_streams_map_.push_back(ControlDesc{
          .type = ControlDesc::Type::Balance,
          .stream_ids = entry.stream_ids,
      });
    }
  }
}

AudioHandler::~AudioHandler() { audio_mixer_->Stop(); }

void AudioHandler::Start() {
  server_thread_ = std::thread([this]() { Loop(); });
  audio_mixer_->Start();
}

[[noreturn]] void AudioHandler::Loop() {
  for (;;) {
    // Scale tx/rx shm for multi-substream virtio-snd topologies.
    const uint32_t shm_len = streams_.size() > 4 ? 524288 : 262144;
    auto audio_client = audio_server_->AcceptClient(
        streams_.size(), NUM_JACKS, chmaps_.size(), controls_.size(),
        shm_len /* tx_shm_len */, shm_len /* rx_shm_len */);
    CHECK(audio_client) << "Failed to create audio client connection instance";

    std::thread playback_thread([this, &audio_client]() {
      while (audio_client->ReceivePlayback(*this)) {
      }
    });
    std::thread capture_thread([this, &audio_client]() {
      while (audio_client->ReceiveCapture(*this)) {
      }
    });
    // Wait for the client to do something
    while (audio_client->ReceiveCommands(*this)) {
    }
    playback_thread.join();
    capture_thread.join();
  }
}

void AudioHandler::StreamsInfo(StreamInfoCommand& cmd) {
  if (cmd.start_id() >= streams_.size() ||
      cmd.start_id() + cmd.count() > streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG, {});
    return;
  }
  std::vector<virtio_snd_pcm_info> stream_info(
      &streams_[cmd.start_id()], &streams_[0] + cmd.start_id() + cmd.count());
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK, stream_info);
}

void AudioHandler::SetStreamParameters(StreamSetParamsCommand& cmd) {
  if (cmd.stream_id() >= streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  const auto& stream_info = streams_[cmd.stream_id()];
  auto bits_per_sample = BitsPerSample(cmd.format());
  auto sample_rate = SampleRate(cmd.rate());
  auto channels = cmd.channels();
  if (bits_per_sample <= 0 || sample_rate <= 0 ||
      channels < stream_info.channels_min ||
      channels > stream_info.channels_max) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(stream_descs_[cmd.stream_id()].mtx);
    stream_descs_[cmd.stream_id()].format = cmd.format();
    stream_descs_[cmd.stream_id()].bits_per_sample = bits_per_sample;
    stream_descs_[cmd.stream_id()].sample_rate = sample_rate;
    stream_descs_[cmd.stream_id()].channels = channels;
    stream_descs_[cmd.stream_id()].holding_buffer.clear();
  }
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK);
}

void AudioHandler::PrepareStream(StreamControlCommand& cmd) {
  if (cmd.stream_id() >= streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK);
}

void AudioHandler::ReleaseStream(StreamControlCommand& cmd) {
  if (cmd.stream_id() >= streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(stream_descs_[cmd.stream_id()].mtx);
    stream_descs_[cmd.stream_id()].holding_buffer.clear();
  }
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK);
}

void AudioHandler::StartStream(StreamControlCommand& cmd) {
  if (cmd.stream_id() >= streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  StreamDesc& stream_desc = stream_descs_[cmd.stream_id()];
  {
    std::lock_guard<std::mutex> lock(stream_desc.mtx);
    stream_desc.active = true;
  }
  if (IsCapture(cmd.stream_id())) {
    // Drop audio the source buffered while the stream was stopped.
    capture_sources_[cmd.stream_id()]->Reset();
  }
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK);
}

void AudioHandler::StopStream(StreamControlCommand& cmd) {
  if (cmd.stream_id() >= streams_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }
  StreamDesc& stream_desc = stream_descs_[cmd.stream_id()];
  {
    std::lock_guard<std::mutex> lock(stream_desc.mtx);
    stream_desc.active = false;
    stream_desc.holding_buffer.clear();
  }
  audio_mixer_->OnStreamStopped(cmd.stream_id());
  if (audio_tap_) {
    audio_tap_->OnStreamStopped(cmd.stream_id());
  }
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK);
}

void AudioHandler::ChmapsInfo(ChmapInfoCommand& cmd) {
  if (cmd.start_id() >= chmaps_.size() ||
      cmd.start_id() + cmd.count() > chmaps_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG, {});
    return;
  }
  std::vector<virtio_snd_chmap_info> chmap_info(
      &chmaps_[cmd.start_id()], &chmaps_[cmd.start_id()] + cmd.count());
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK, chmap_info);
}

void AudioHandler::JacksInfo(JackInfoCommand& cmd) {
  if (cmd.start_id() >= NUM_JACKS || cmd.start_id() + cmd.count() > NUM_JACKS) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG, {});
    return;
  }
  std::vector<virtio_snd_jack_info> jack_info(
      &JACKS[cmd.start_id()], &JACKS[cmd.start_id()] + cmd.count());
  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK, jack_info);
}

void AudioHandler::ControlsInfo(ControlInfoCommand& cmd) {
  if (cmd.start_id() + cmd.count() > controls_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG, {});
    return;
  }

  cmd.Reply(AudioStatus::VIRTIO_SND_S_OK,
            {controls_.cbegin() + cmd.start_id(), cmd.count()});
}

AudioStatus AudioHandler::HandleControlMute(ControlCommand& cmd) {
  const ControlDesc& desc = controls_to_streams_map_[cmd.control_id()];
  if (desc.stream_ids.empty()) {
    return AudioStatus::VIRTIO_SND_S_BAD_MSG;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_READ) {
    StreamDesc& stream = stream_descs_[desc.stream_ids.front()];
    std::lock_guard<std::mutex> lock(stream.mtx);
    const uint32_t reported = desc.alsa_switch_polarity
                                  ? (stream.muted ? 0 : 1)
                                  : (stream.muted ? 1 : 0);
    cmd.value()->value.integer[0] = Le32(reported);
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_WRITE) {
    const uint32_t val = cmd.value()->value.integer[0].as_uint32_t();
    // For VIRTIO_SND_CTL_TYPE_BOOLEAN, the guest driver (virtio_snd)
    // inherently knows that the control acts as a toggle. It implicitly
    // enforces a minimum of 0 and a maximum of 1.
    if (val > 1) {
      return AudioStatus::VIRTIO_SND_S_BAD_MSG;
    }

    const bool muted = desc.alsa_switch_polarity ? (val == 0) : (val == 1);
    for (const size_t sid : desc.stream_ids) {
      std::lock_guard<std::mutex> lock(stream_descs_[sid].mtx);
      stream_descs_[sid].muted = muted;
    }
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  return AudioStatus::VIRTIO_SND_S_NOT_SUPP;
}

AudioStatus AudioHandler::HandleControlVolume(ControlCommand& cmd) {
  const ControlDesc& desc = controls_to_streams_map_[cmd.control_id()];
  if (desc.stream_ids.empty()) {
    return AudioStatus::VIRTIO_SND_S_BAD_MSG;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_READ) {
    StreamDesc& stream = stream_descs_[desc.stream_ids.front()];
    std::lock_guard<std::mutex> lock(stream.mtx);
    cmd.value()->value.integer[0] = Le32(stream.volume.current);
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_WRITE) {
    const uint32_t val = cmd.value()->value.integer[0].as_uint32_t();
    uint32_t min_val = 0;
    uint32_t max_val = 0;
    {
      StreamDesc& first = stream_descs_[desc.stream_ids.front()];
      std::lock_guard<std::mutex> lock(first.mtx);
      min_val = first.volume.min;
      max_val = first.volume.max;
    }
    if (val < min_val || val > max_val) {
      VLOG(0) << "Wrong volume value for control " << cmd.control_id()
              << " provided: " << val;
      return AudioStatus::VIRTIO_SND_S_BAD_MSG;
    }
    VLOG(0) << "Setting volume for control " << cmd.control_id() << " to "
            << val;
    for (const size_t sid : desc.stream_ids) {
      std::lock_guard<std::mutex> lock(stream_descs_[sid].mtx);
      stream_descs_[sid].volume.current = val;
    }
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  return AudioStatus::VIRTIO_SND_S_NOT_SUPP;
}

AudioStatus AudioHandler::HandleControlDuck(ControlCommand& cmd) {
  const ControlDesc& desc = controls_to_streams_map_[cmd.control_id()];
  if (desc.stream_ids.empty()) {
    return AudioStatus::VIRTIO_SND_S_BAD_MSG;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_READ) {
    StreamDesc& stream = stream_descs_[desc.stream_ids.front()];
    std::lock_guard<std::mutex> lock(stream.mtx);
    cmd.value()->value.integer[0] = Le32(stream.ducked ? 1 : 0);
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_WRITE) {
    const uint32_t val = cmd.value()->value.integer[0].as_uint32_t();
    if (val > 1) {
      return AudioStatus::VIRTIO_SND_S_BAD_MSG;
    }
    VLOG(1) << "Setting duck for control " << cmd.control_id() << " to " << val;
    for (const size_t sid : desc.stream_ids) {
      std::lock_guard<std::mutex> lock(stream_descs_[sid].mtx);
      stream_descs_[sid].ducked = val == 1;
    }
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  return AudioStatus::VIRTIO_SND_S_NOT_SUPP;
}

AudioStatus AudioHandler::HandleControlFadeBalance(ControlCommand& cmd) {
  const ControlDesc& control = controls_to_streams_map_[cmd.control_id()];
  if (control.stream_ids.empty()) {
    return AudioStatus::VIRTIO_SND_S_BAD_MSG;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_READ) {
    StreamDesc& stream = stream_descs_[control.stream_ids.front()];
    std::lock_guard<std::mutex> lock(stream.mtx);
    const float level =
        control.type == ControlDesc::Type::Fade ? stream.fade : stream.balance;
    cmd.value()->value.integer[0] =
        Le32(static_cast<uint32_t>(std::lround(level * kFadeBalanceMax)));
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  if (cmd.type() == AudioCommandType::VIRTIO_SND_R_CTL_WRITE) {
    const int32_t val =
        static_cast<int32_t>(cmd.value()->value.integer[0].as_uint32_t());
    if (val < kFadeBalanceMin || val > kFadeBalanceMax) {
      VLOG(0) << "Wrong fade/balance value for control " << cmd.control_id()
              << " provided: " << val;
      return AudioStatus::VIRTIO_SND_S_BAD_MSG;
    }
    VLOG(1) << "Setting fade/balance control " << cmd.control_id() << " to "
            << val;
    const float scaled = static_cast<float>(val) / kFadeBalanceMax;
    for (const size_t sid : control.stream_ids) {
      StreamDesc& stream = stream_descs_[sid];
      std::lock_guard<std::mutex> lock(stream.mtx);
      if (control.type == ControlDesc::Type::Fade) {
        stream.fade = scaled;
      } else {
        stream.balance = scaled;
      }
    }
    return AudioStatus::VIRTIO_SND_S_OK;
  }

  return AudioStatus::VIRTIO_SND_S_NOT_SUPP;
}

void AudioHandler::OnControlCommand(ControlCommand& cmd) {
  const auto id = cmd.control_id();
  if (id >= controls_.size()) {
    cmd.Reply(AudioStatus::VIRTIO_SND_S_BAD_MSG);
    return;
  }

  auto result = AudioStatus::VIRTIO_SND_S_NOT_SUPP;
  switch (controls_to_streams_map_[id].type) {
    case ControlDesc::Type::Mute:
      result = HandleControlMute(cmd);
      break;
    case ControlDesc::Type::Volume:
      result = HandleControlVolume(cmd);
      break;
    case ControlDesc::Type::Duck:
      result = HandleControlDuck(cmd);
      break;
    case ControlDesc::Type::Fade:
    case ControlDesc::Type::Balance:
      result = HandleControlFadeBalance(cmd);
      break;
  }
  cmd.Reply(result);
}

void AudioHandler::OnPlaybackBuffer(TxBuffer buffer) {
  const auto stream_id = buffer.stream_id();
  // Invalid or capture streams shouldn't send tx buffers
  if (stream_id >= streams_.size() || IsCapture(stream_id)) {
    VLOG(0) << "Invalid or capture streams have sent tx buffers";
    buffer.SendStatus(AudioStatus::VIRTIO_SND_S_BAD_MSG, 0, 0);
    return;
  }

  uint32_t sample_rate = 0;
  uint32_t pcm_device_id = 0;
  uint8_t channels = 0;
  uint8_t bits_per_channel = 0;
  uint8_t format = 0;
  float volume = 0;
  float fade = 0;
  float balance = 0;
  bool ducked = false;
  bool muted = false;
  {
    auto& stream_desc = stream_descs_[stream_id];
    std::lock_guard<std::mutex> lock(stream_desc.mtx);

    volume = stream_desc.volume.GetCurrentVolumeLevel();
    muted = stream_desc.muted;

    // A buffer may be received for an inactive stream if we were slow to
    // process it and the other side stopped the stream. Quietly ignore it in
    // that case
    if (!stream_desc.active) {
      buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
      return;
    }

    sample_rate = stream_desc.sample_rate;
    pcm_device_id = stream_desc.pcm_device_id;
    channels = stream_desc.channels;
    bits_per_channel = stream_desc.bits_per_sample;
    format = stream_desc.format;
    fade = stream_desc.fade;
    balance = stream_desc.balance;
    ducked = stream_desc.ducked;
  }
  const bool silenced = muted || volume == 0;
  if (!silenced) {
    audio_mixer_->OnPlayback(stream_id, sample_rate, channels, bits_per_channel,
                             volume, fade, balance, ducked, buffer.get(),
                             buffer.len());
  }
  if (audio_tap_ && audio_tap_->WantsPlayback()) {
    const uint8_t* tap_data = buffer.get();
    std::vector<uint8_t> local_scratch;
    if (silenced) {
      local_scratch.assign(buffer.len(), 0);
      tap_data = local_scratch.data();
    } else if (volume < 1.0f) {
      local_scratch.assign(buffer.get(), buffer.get() + buffer.len());
      ApplyPcmVolume(format, local_scratch.data(), local_scratch.size(),
                     volume);
      tap_data = local_scratch.data();
    }
    audio_tap_->OnPlayback(stream_id, sample_rate, channels, bits_per_channel,
                           tap_data, buffer.len(), pcm_device_id);
  }
  buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
}

void AudioHandler::OnCaptureBuffer(RxBuffer buffer) {
  uint8_t* const rx_buffer = buffer.get();
  size_t bytes_read = 0;
  float volume = 0;
  uint8_t format = 0;
  bool is_muted_by_control = false;

  const uint32_t stream_id = buffer.stream_id();
  // Invalid or playback streams shouldn't send rx buffers.
  if (stream_id >= streams_.size() || !IsCapture(stream_id)) {
    LOG(ERROR) << "Received capture buffers on invalid or playback stream "
               << stream_id;
    buffer.SendStatus(AudioStatus::VIRTIO_SND_S_BAD_MSG, 0, 0);
    return;
  }

  StreamDesc& stream_desc = stream_descs_[stream_id];
  bool active = false;
  bool is_virtual_tuner = false;
  uint32_t sample_rate = 0;
  uint8_t channels = 0;
  uint8_t bits_per_sample = 0;
  {
    std::lock_guard<std::mutex> lock(stream_desc.mtx);
    active = stream_desc.active;
    is_virtual_tuner = stream_desc.is_virtual_tuner;
    sample_rate = stream_desc.sample_rate;
    channels = stream_desc.channels;
    bits_per_sample = stream_desc.bits_per_sample;
    volume = stream_desc.volume.GetCurrentVolumeLevel();
    is_muted_by_control = stream_desc.muted;
    format = stream_desc.format;
  }
  // A buffer may be received for an inactive stream if we were slow to
  // process it and the other side stopped the stream. Quietly ignore it in
  // that case.
  if (!active) {
    buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
    return;
  }

  const bool filled_by_tap =
      audio_tap_ != nullptr && !is_virtual_tuner &&
      audio_tap_->FillCapture(stream_id, rx_buffer, buffer.len(), sample_rate,
                              channels, bits_per_sample);
  if (filled_by_tap) {
    bytes_read = buffer.len();
  } else {
    std::lock_guard<std::mutex> lock(stream_desc.mtx);

    if (!stream_desc.active) {
      buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
      return;
    }
    volume = stream_desc.volume.GetCurrentVolumeLevel();
    is_muted_by_control = stream_desc.muted;
    format = stream_desc.format;
    const uint32_t bytes_per_sample = stream_desc.bits_per_sample / 8;
    const uint32_t samples_per_channel = stream_desc.sample_rate / 100;
    const size_t bytes_per_request = static_cast<size_t>(samples_per_channel) *
                                     bytes_per_sample * stream_desc.channels;
    if (bytes_per_request == 0 || !capture_sources_[stream_id]) {
      std::memset(rx_buffer, 0, buffer.len());
      buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
      return;
    }

    // Fill remaining data from previous iteration. The leftover can be larger
    // than this buffer when the guest posts buffers smaller than 10ms, so take
    // at most buffer.len() bytes and keep the rest for the next buffer.
    // Otherwise bytes_read > buffer.len() and the unsigned subtractions below
    // underflow, writing past the end of rx_buffer.
    std::vector<uint8_t>& holding_buffer = stream_desc.holding_buffer;
    const size_t from_holding =
        std::min<size_t>(holding_buffer.size(), buffer.len());
    if (from_holding > 0) {
      std::copy(holding_buffer.cbegin(), holding_buffer.cbegin() + from_holding,
                rx_buffer);
      holding_buffer.erase(holding_buffer.begin(),
                           holding_buffer.begin() + from_holding);
      bytes_read = from_holding;
    }

    bool muted = false;
    bool source_failed = false;
    while (buffer.len() - bytes_read >= bytes_per_request) {
      // Skip the holding buffer in as many reads as possible to avoid the extra
      // copies.
      uint8_t* const write_pos = rx_buffer + bytes_read;
      const int res = capture_sources_[stream_id]->GetMoreAudioData(
          write_pos, bytes_per_sample, samples_per_channel,
          stream_desc.channels, stream_desc.sample_rate, muted);
      if (res < 0) {
        // This is likely a recoverable error, log the error but don't let the
        // VMM know about it so that it doesn't crash.
        LOG(ERROR) << "Failed to receive audio data from client";
        source_failed = true;
        break;
      }
      if (muted) {
        // The source is muted, just fill the buffer with zeros and return.
        std::memset(rx_buffer + bytes_read, 0, buffer.len() - bytes_read);
        bytes_read = buffer.len();
        break;
      }
      if (res == 0) {
        break;
      }
      const size_t bytes_received =
          static_cast<size_t>(res) * bytes_per_sample * stream_desc.channels;
      bytes_read += std::min<size_t>(bytes_received, buffer.len() - bytes_read);
    }
    if (!source_failed && bytes_read < buffer.len()) {
      // There is some buffer left to fill, but it's less than 10ms, read into
      // holding buffer to ensure the remainder is kept around for future reads.
      holding_buffer.resize(bytes_per_request);
      const int res = capture_sources_[stream_id]->GetMoreAudioData(
          holding_buffer.data(), bytes_per_sample, samples_per_channel,
          stream_desc.channels, stream_desc.sample_rate, muted);
      if (res < 0) {
        // This is likely a recoverable error, log the error but don't let the
        // VMM know about it so that it doesn't crash.
        holding_buffer.clear();
        LOG(ERROR) << "Failed to receive audio data from client";
      } else if (muted) {
        // The source is muted, discard the temporary buffer and fill zeros.
        holding_buffer.clear();
        std::memset(rx_buffer + bytes_read, 0, buffer.len() - bytes_read);
        bytes_read = buffer.len();
      } else {
        const size_t bytes_received =
            static_cast<size_t>(res) * bytes_per_sample * stream_desc.channels;
        holding_buffer.resize(
            std::min<size_t>(bytes_received, bytes_per_request));
        const size_t bytes_to_read =
            std::min<size_t>(buffer.len() - bytes_read, holding_buffer.size());
        std::copy(holding_buffer.data(), holding_buffer.data() + bytes_to_read,
                  rx_buffer + bytes_read);
        bytes_read += bytes_to_read;

        const size_t new_size = holding_buffer.size() - bytes_to_read;
        if (new_size > 0) {
          std::memmove(holding_buffer.data(),
                       holding_buffer.data() + bytes_to_read, new_size);
        }
        holding_buffer.resize(new_size);
      }
    }
  }

  if (bytes_read < buffer.len()) {
    std::memset(rx_buffer + bytes_read, 0, buffer.len() - bytes_read);
    bytes_read = buffer.len();
  }

  if (is_muted_by_control) {
    std::memset(rx_buffer, 0, bytes_read);
  } else if (volume < 1.) {
    ApplyPcmVolume(format, rx_buffer, bytes_read, volume);
  }

  buffer.SendStatus(AudioStatus::VIRTIO_SND_S_OK, 0, buffer.len());
}

bool AudioHandler::IsCapture(uint32_t stream_id) const {
  CHECK(stream_id < streams_.size()) << "Invalid stream id: " << stream_id;
  return streams_[stream_id].direction ==
         (uint8_t)AudioStreamDirection::VIRTIO_SND_D_INPUT;
}

}  // namespace cuttlefish
