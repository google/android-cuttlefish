/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include <gtest/gtest.h>
#include <stdlib.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/cf_endian.h"
#include "cuttlefish/host/frontend/webrtc/audio_handler.h"
#include "cuttlefish/host/frontend/webrtc/audio_settings.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/audio_source.h"
#include "cuttlefish/host/frontend/webrtc/libdevice/audio_frame_buffer.h"
#include "cuttlefish/host/frontend/webrtc/libdevice/audio_sink.h"
#include "cuttlefish/host/libs/audio_connector/buffers.h"
#include "cuttlefish/host/libs/audio_connector/commands.h"
#include "cuttlefish/host/libs/audio_connector/server.h"
#include "cuttlefish/host/libs/audio_connector/shm_layout.h"

namespace cuttlefish {
namespace {

constexpr int kChannels = 2;
constexpr size_t kSamplesPer10Ms = 480;
constexpr size_t k10MsBytes = kSamplesPer10Ms * kChannels * sizeof(int16_t);

class FixedSampleSource : public webrtc_streaming::AudioSource {
 public:
  explicit FixedSampleSource(int16_t sample) : sample_(sample) {}

  int GetMoreAudioData(void* data, int, int samples_per_channel,
                       int num_channels, int, bool& muted) override {
    muted = false;
    int16_t* const samples = static_cast<int16_t*>(data);
    for (int i = 0; i < samples_per_channel * num_channels; ++i) {
      samples[i] = sample_;
    }
    return samples_per_channel;
  }

 private:
  const int16_t sample_;
};

class NullAudioSink : public webrtc_streaming::AudioSink {
 public:
  void OnFrame(const webrtc_streaming::AudioFrameBuffer&, int64_t) override {}
};

std::vector<int16_t> Capture10Ms(AudioHandler& handler, uint32_t stream_id) {
  std::vector<uint8_t> shm(k10MsBytes, 0);
  AudioStatus status = AudioStatus::NOT_SET;
  RxBuffer buffer(virtio_snd_pcm_xfer{.stream_id = Le32(stream_id)}, shm.data(),
                  shm.size(),
                  [&status](AudioStatus s, uint32_t, uint32_t) { status = s; });
  handler.OnCaptureBuffer(std::move(buffer));
  EXPECT_EQ(status, AudioStatus::VIRTIO_SND_S_OK);

  std::vector<int16_t> samples(shm.size() / sizeof(int16_t));
  std::memcpy(samples.data(), shm.data(), shm.size());
  return samples;
}

TEST(AudioHandlerTopologyTest,
     MultiSubstreamExpansionChmapDedupeAndStandardAlsaControls) {
  std::string tmpl = (std::filesystem::temp_directory_path() /
                      "audio_handler_topology_test_XXXXXX")
                         .string();
  char* const created = mkdtemp(tmpl.data());
  ASSERT_NE(created, nullptr);
  const std::filesystem::path temp_dir(created);
  const std::filesystem::path tap_dir = temp_dir / "audio_tap";
  ASSERT_TRUE(std::filesystem::create_directory(tap_dir));
  {
    std::ofstream ofs(tap_dir / "capture_enable",
                      std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs << "tok1\n";
  }

  constexpr AudioStreamSettings::VolumeControl kVolume = {
      .min = 0, .max = 100, .step = 1};
  const std::vector<AudioStreamSettings> settings = {
      {.id = 0,
       .pcm_device_id = 0,
       .substreams_count = 2,
       .direction = AudioStreamSettings::Direction::Capture,
       .has_mute_control = true,
       .master_volume_control = kVolume,
       .standard_alsa_names = true},
      {.id = 1,
       .pcm_device_id = 1,
       .substreams_count = 1,
       .direction = AudioStreamSettings::Direction::Capture,
       .virtual_tuner = true},
      {.id = 0,
       .pcm_device_id = 0,
       .substreams_count = 3,
       .direction = AudioStreamSettings::Direction::Playback,
       .has_mute_control = true,
       .master_volume_control = kVolume,
       .standard_alsa_names = true},
      {.id = 2,
       .pcm_device_id = 2,
       .substreams_count = 2,
       .direction = AudioStreamSettings::Direction::Playback},
  };
  const std::shared_ptr<FixedSampleSource> mic =
      std::make_shared<FixedSampleSource>(1000);
  const std::shared_ptr<FixedSampleSource> tuner =
      std::make_shared<FixedSampleSource>(2000);
  AudioHandler handler(std::make_unique<AudioServer>(SharedFD()),
                       std::make_shared<NullAudioSink>(), mic, tuner, settings,
                       AudioMixerSettings{}, tap_dir.string());

  // 2 capture + 1 tuner + 3 playback(dev0) + 2 playback(dev2) = 8 streams.
  std::vector<virtio_snd_pcm_info> stream_infos(8);
  StreamInfoCommand info_cmd(0, stream_infos.size(), stream_infos.data());
  handler.StreamsInfo(info_cmd);
  ASSERT_EQ(info_cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
  EXPECT_EQ(stream_infos[0].hdr.hda_fn_nid.as_uint32_t(), 0u);
  EXPECT_EQ(stream_infos[1].hdr.hda_fn_nid.as_uint32_t(), 0u);
  EXPECT_EQ(stream_infos[2].hdr.hda_fn_nid.as_uint32_t(), 1u);
  EXPECT_EQ(stream_infos[3].hdr.hda_fn_nid.as_uint32_t(), 0u);
  EXPECT_EQ(stream_infos[4].hdr.hda_fn_nid.as_uint32_t(), 0u);
  EXPECT_EQ(stream_infos[5].hdr.hda_fn_nid.as_uint32_t(), 0u);
  EXPECT_EQ(stream_infos[6].hdr.hda_fn_nid.as_uint32_t(), 2u);
  EXPECT_EQ(stream_infos[7].hdr.hda_fn_nid.as_uint32_t(), 2u);

  // Channel maps deduplicated per unique (pcm_device_id, direction, layout): 4.
  std::vector<virtio_snd_chmap_info> chmaps(4);
  ChmapInfoCommand chmap_cmd(0, chmaps.size(), chmaps.data());
  handler.ChmapsInfo(chmap_cmd);
  ASSERT_EQ(chmap_cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
  std::vector<virtio_snd_chmap_info> extra_chmaps(5);
  ChmapInfoCommand bad_chmap(0, extra_chmaps.size(), extra_chmaps.data());
  handler.ChmapsInfo(bad_chmap);
  EXPECT_EQ(bad_chmap.status(), AudioStatus::VIRTIO_SND_S_BAD_MSG);

  // Standard ALSA control names and initial switch polarity (1 = unmuted).
  std::vector<virtio_snd_ctl_info> ctls(4);
  ControlInfoCommand ctl_cmd(0, ctls.size(), ctls.data());
  handler.ControlsInfo(ctl_cmd);
  ASSERT_EQ(ctl_cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
  EXPECT_STREQ(reinterpret_cast<const char*>(ctls[0].name), "Capture Switch");
  EXPECT_STREQ(reinterpret_cast<const char*>(ctls[1].name), "Capture Volume");
  EXPECT_STREQ(reinterpret_cast<const char*>(ctls[2].name),
               "Master Playback Switch");
  EXPECT_STREQ(reinterpret_cast<const char*>(ctls[3].name),
               "Master Playback Volume");

  virtio_snd_ctl_value val{};
  ControlCommand read_cap_sw(AudioCommandType::VIRTIO_SND_R_CTL_READ, 0, &val);
  handler.OnControlCommand(read_cap_sw);
  ASSERT_EQ(read_cap_sw.status(), AudioStatus::VIRTIO_SND_S_OK);
  EXPECT_EQ(val.value.integer[0].as_uint32_t(), 1u);

  // Mute Capture Switch (0 = muted) and verify non-tuner capture is silenced
  // while virtual_tuner (stream 2) remains unaffected.
  for (uint32_t sid : {0u, 1u, 2u, 6u}) {
    StreamSetParamsCommand params(
        sid, 4 * k10MsBytes, k10MsBytes, 0, kChannels,
        static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16),
        static_cast<uint8_t>(AudioStreamRate::VIRTIO_SND_PCM_RATE_48000));
    handler.SetStreamParameters(params);
    ASSERT_EQ(params.status(), AudioStatus::VIRTIO_SND_S_OK);
    StreamControlCommand start(AudioCommandType::VIRTIO_SND_R_PCM_START, sid);
    handler.StartStream(start);
    ASSERT_EQ(start.status(), AudioStatus::VIRTIO_SND_S_OK);
  }
  val = {};
  val.value.integer[0] = Le32(0);
  ControlCommand mute_cap(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 0, &val);
  handler.OnControlCommand(mute_cap);
  ASSERT_EQ(mute_cap.status(), AudioStatus::VIRTIO_SND_S_OK);

  EXPECT_EQ(Capture10Ms(handler, 0),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, 0));
  EXPECT_EQ(Capture10Ms(handler, 1),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, 0));
  EXPECT_EQ(Capture10Ms(handler, 2),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, 2000));

  // Set Master Playback Volume (ctl 3) to 50% and send playback on dev 2
  // (stream 6); tap capture must reflect 50% scaling and pcm_device_id=2.
  val = {};
  val.value.integer[0] = Le32(50);
  ControlCommand pb_vol(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 3, &val);
  handler.OnControlCommand(pb_vol);
  ASSERT_EQ(pb_vol.status(), AudioStatus::VIRTIO_SND_S_OK);

  std::vector<int16_t> samples = {2000, -2000};
  AudioStatus tx_status = AudioStatus::NOT_SET;
  TxBuffer tx(
      virtio_snd_pcm_xfer{.stream_id = Le32(6)},
      reinterpret_cast<uint8_t*>(samples.data()),
      samples.size() * sizeof(int16_t),
      [&tx_status](AudioStatus s, uint32_t, uint32_t) { tx_status = s; });
  handler.OnPlaybackBuffer(std::move(tx));
  EXPECT_EQ(tx_status, AudioStatus::VIRTIO_SND_S_OK);

  std::ifstream meta_ifs(tap_dir / "playback_stream_6.meta");
  ASSERT_TRUE(meta_ifs.is_open());
  const std::string meta((std::istreambuf_iterator<char>(meta_ifs)),
                         std::istreambuf_iterator<char>());
  EXPECT_NE(meta.find("pcm_device_id=2"), std::string::npos);

  std::ifstream pcm_ifs(tap_dir / "playback_stream_6.pcm", std::ios::binary);
  ASSERT_TRUE(pcm_ifs.is_open());
  const std::string raw((std::istreambuf_iterator<char>(pcm_ifs)),
                        std::istreambuf_iterator<char>());
  ASSERT_EQ(raw.size(), samples.size() * sizeof(int16_t));
  std::vector<int16_t> out(samples.size());
  std::memcpy(out.data(), raw.data(), raw.size());
  EXPECT_EQ(out, (std::vector<int16_t>{1000, -1000}));

  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
}

TEST(AudioHandlerTopologyDeathTest, RejectsConflictingMasterAndPerStreamVol) {
  constexpr AudioStreamSettings::VolumeControl kVol = {
      .min = 0, .max = 100, .step = 1};
  const std::vector<AudioStreamSettings> settings = {
      {.id = 0,
       .direction = AudioStreamSettings::Direction::Playback,
       .master_volume_control = kVol,
       .standard_alsa_names = true},
      {.id = 1,
       .direction = AudioStreamSettings::Direction::Playback,
       .master_volume_control = kVol},
  };
  EXPECT_DEATH(AudioHandler(std::make_unique<AudioServer>(SharedFD()),
                            std::make_shared<NullAudioSink>(),
                            std::make_shared<FixedSampleSource>(0), settings,
                            AudioMixerSettings{}),
               "conflicting volume controls");
}

TEST(AudioHandlerTopologyDeathTest, RejectsOutOfRangeSubstreamsAndDeviceId) {
  const std::vector<AudioStreamSettings> too_many_subs = {
      {.id = 0,
       .substreams_count = 65,
       .direction = AudioStreamSettings::Direction::Playback},
  };
  EXPECT_DEATH(AudioHandler(std::make_unique<AudioServer>(SharedFD()),
                            std::make_shared<NullAudioSink>(),
                            std::make_shared<FixedSampleSource>(0),
                            too_many_subs, AudioMixerSettings{}),
               "substreams_count exceeds maximum");

  const std::vector<AudioStreamSettings> bad_dev_id = {
      {.id = 0,
       .pcm_device_id = 65,
       .direction = AudioStreamSettings::Direction::Playback},
  };
  EXPECT_DEATH(AudioHandler(std::make_unique<AudioServer>(SharedFD()),
                            std::make_shared<NullAudioSink>(),
                            std::make_shared<FixedSampleSource>(0), bad_dev_id,
                            AudioMixerSettings{}),
               "pcm_device_id exceeds maximum");

  const std::vector<AudioStreamSettings> multi_tuner = {
      {.id = 0,
       .substreams_count = 2,
       .direction = AudioStreamSettings::Direction::Capture,
       .virtual_tuner = true},
  };
  EXPECT_DEATH(AudioHandler(std::make_unique<AudioServer>(SharedFD()),
                            std::make_shared<NullAudioSink>(),
                            std::make_shared<FixedSampleSource>(0),
                            std::make_shared<FixedSampleSource>(0), multi_tuner,
                            AudioMixerSettings{}),
               "single substream");
}

}  // namespace
}  // namespace cuttlefish
