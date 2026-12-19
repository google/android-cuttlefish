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

void ConfigureAndStart(AudioHandler& handler, uint32_t stream_id) {
  StreamSetParamsCommand params(
      stream_id, /*buffer_bytes=*/4 * k10MsBytes, /*period_bytes=*/k10MsBytes,
      /*features=*/0, kChannels,
      static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16),
      static_cast<uint8_t>(AudioStreamRate::VIRTIO_SND_PCM_RATE_48000));
  handler.SetStreamParameters(params);
  ASSERT_EQ(params.status(), AudioStatus::VIRTIO_SND_S_OK);

  StreamControlCommand start_cmd(AudioCommandType::VIRTIO_SND_R_PCM_START,
                                 stream_id);
  handler.StartStream(start_cmd);
  ASSERT_EQ(start_cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
}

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

TEST(AudioHandlerTapTest, PlaybackCaptureCaptureVolumeAndTunerBypass) {
  std::string tmpl =
      (std::filesystem::temp_directory_path() / "audio_handler_tap_test_XXXXXX")
          .string();
  char* const created = mkdtemp(tmpl.data());
  ASSERT_NE(created, nullptr);
  const std::filesystem::path temp_dir(created);
  const std::filesystem::path tap_dir = temp_dir / "audio_tap";
  ASSERT_TRUE(std::filesystem::create_directory(tap_dir));

  const auto write_file = [&](const std::string& name,
                              const std::string& content) {
    std::ofstream ofs(tap_dir / name, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ASSERT_TRUE(ofs.good());
  };
  write_file("capture_enable", "tok1\n");
  const std::vector<int16_t> inject_pattern = {-1000, 1000};
  write_file("inject_mic.pcm",
             std::string(reinterpret_cast<const char*>(inject_pattern.data()),
                         inject_pattern.size() * sizeof(int16_t)));

  constexpr AudioStreamSettings::VolumeControl kVolume = {
      .min = 0, .max = 100, .step = 1};
  const std::vector<AudioStreamSettings> settings = {
      {.id = 0,
       .direction = AudioStreamSettings::Direction::Capture,
       .master_volume_control = kVolume},
      {.id = 1,
       .direction = AudioStreamSettings::Direction::Capture,
       .virtual_tuner = true},
      {.id = 0,
       .direction = AudioStreamSettings::Direction::Playback,
       .has_mute_control = true,
       .master_volume_control = kVolume},
  };
  const std::shared_ptr<FixedSampleSource> mic_source =
      std::make_shared<FixedSampleSource>(1111);
  const std::shared_ptr<FixedSampleSource> tuner_source =
      std::make_shared<FixedSampleSource>(2222);
  AudioHandler handler(std::make_unique<AudioServer>(SharedFD()),
                       std::make_shared<NullAudioSink>(), mic_source,
                       tuner_source, settings, AudioMixerSettings{},
                       tap_dir.string());

  ConfigureAndStart(handler, /*stream_id=*/0);
  ConfigureAndStart(handler, /*stream_id=*/1);
  ConfigureAndStart(handler, /*stream_id=*/2);

  // Set capture volume (control 0) to 50%; injected negative S16 samples must
  // scale preserving sign.
  virtio_snd_ctl_value val{};
  val.value.integer[0] = Le32(50);
  ControlCommand cap_vol(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 0, &val);
  handler.OnControlCommand(cap_vol);
  ASSERT_EQ(cap_vol.status(), AudioStatus::VIRTIO_SND_S_OK);

  const std::vector<int16_t> cap_mic = Capture10Ms(handler, /*stream_id=*/0);
  ASSERT_GE(cap_mic.size(), 4u);
  EXPECT_EQ(cap_mic[0], -500);
  EXPECT_EQ(cap_mic[1], 500);
  EXPECT_EQ(cap_mic[2], -500);
  EXPECT_EQ(cap_mic[3], 500);

  // Virtual tuner capture stream (stream 1) must bypass AudioTap and read from
  // tuner_source directly.
  EXPECT_EQ(Capture10Ms(handler, /*stream_id=*/1),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, 2222));

  // Scale playback volume (control 2) to 50%, send samples, then mute (control
  // 1) and send again; AudioTap must observe scaled samples then silence.
  val = {};
  val.value.integer[0] = Le32(50);
  ControlCommand pb_vol(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 2, &val);
  handler.OnControlCommand(pb_vol);
  ASSERT_EQ(pb_vol.status(), AudioStatus::VIRTIO_SND_S_OK);

  const std::vector<int16_t> samples = {2000, -2000, 4000, -4000};
  const auto send_tx = [&](const std::vector<int16_t>& pcm) {
    AudioStatus status = AudioStatus::NOT_SET;
    TxBuffer tx(
        virtio_snd_pcm_xfer{.stream_id = Le32(2)},
        const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(pcm.data())),
        pcm.size() * sizeof(int16_t),
        [&status](AudioStatus s, uint32_t, uint32_t) { status = s; });
    handler.OnPlaybackBuffer(std::move(tx));
    EXPECT_EQ(status, AudioStatus::VIRTIO_SND_S_OK);
  };
  send_tx(samples);

  val = {};
  val.value.integer[0] = Le32(1);
  ControlCommand pb_mute(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 1, &val);
  handler.OnControlCommand(pb_mute);
  ASSERT_EQ(pb_mute.status(), AudioStatus::VIRTIO_SND_S_OK);
  send_tx(samples);

  std::ifstream ifs(tap_dir / "playback_stream_2.pcm", std::ios::binary);
  ASSERT_TRUE(ifs.is_open());
  const std::string raw((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
  ASSERT_EQ(raw.size(), samples.size() * 2 * sizeof(int16_t));
  std::vector<int16_t> out(samples.size() * 2);
  std::memcpy(out.data(), raw.data(), raw.size());
  EXPECT_EQ(out, (std::vector<int16_t>{1000, -1000, 2000, -2000, 0, 0, 0, 0}));

  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
}

}  // namespace
}  // namespace cuttlefish
