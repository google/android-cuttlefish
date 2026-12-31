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

#include "cuttlefish/host/frontend/webrtc/audio_handler.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/cf_endian.h"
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

// virtio-snd stream ids as AudioHandler numbers them: capture streams first,
// then playback streams offset by the capture count.
constexpr uint32_t kFirstCaptureStreamId = 0;
constexpr uint32_t kSecondCaptureStreamId = 1;
constexpr uint32_t kPlaybackStreamId = 2;

constexpr int kChannels = 2;
constexpr size_t kSamplesPer10Ms = 480;  // 48 kHz
constexpr size_t k10MsBytes = kSamplesPer10Ms * kChannels * sizeof(int16_t);

constexpr int16_t kDefaultSample = 1111;
constexpr int16_t kTunerSample = 2222;

// Fills every requested sample with a fixed value and records calls.
class FakeAudioSource : public webrtc_streaming::AudioSource {
 public:
  explicit FakeAudioSource(int16_t sample) : sample_(sample) {}

  int GetMoreAudioData(void* data, int bytes_per_sample,
                       int samples_per_channel, int num_channels,
                       int sample_rate, bool& muted) override {
    ++pull_count_;
    if (fail_) {
      muted = false;
      return -1;
    }
    muted = muted_;
    if (muted_) {
      return 0;
    }
    int16_t* samples = static_cast<int16_t*>(data);
    for (int i = 0; i < samples_per_channel * num_channels; ++i) {
      samples[i] = sample_;
    }
    return samples_per_channel;
  }

  void Reset() override { ++reset_count_; }

  void set_muted(bool muted) { muted_ = muted; }
  void set_fail(bool fail) { fail_ = fail; }
  int pull_count() const { return pull_count_; }
  int reset_count() const { return reset_count_; }

 private:
  const int16_t sample_;
  bool muted_ = false;
  bool fail_ = false;
  int pull_count_ = 0;
  int reset_count_ = 0;
};

class NullAudioSink : public webrtc_streaming::AudioSink {
 public:
  void OnFrame(const webrtc_streaming::AudioFrameBuffer&, int64_t) override {}
};

// Two capture streams and one playback stream. The second capture stream is
// marked virtual_tuner if `virtual_tuner` is set.
std::vector<AudioStreamSettings> StreamSettings(bool virtual_tuner) {
  return {
      {.id = 0, .direction = AudioStreamSettings::Direction::Capture},
      {.id = 1,
       .direction = AudioStreamSettings::Direction::Capture,
       .virtual_tuner = virtual_tuner},
      {.id = 0, .direction = AudioStreamSettings::Direction::Playback},
  };
}

// Start() is never called, so the server socket is never used.
std::unique_ptr<AudioHandler> CreateHandler(
    std::shared_ptr<webrtc_streaming::AudioSource> default_source,
    const std::vector<AudioStreamSettings>& stream_settings) {
  return std::make_unique<AudioHandler>(
      std::make_unique<AudioServer>(SharedFD()),
      std::make_shared<NullAudioSink>(), std::move(default_source),
      stream_settings, AudioMixerSettings{});
}

std::unique_ptr<AudioHandler> CreateHandler(
    std::shared_ptr<webrtc_streaming::AudioSource> default_source,
    std::shared_ptr<webrtc_streaming::AudioSource> tuner_source,
    const std::vector<AudioStreamSettings>& stream_settings) {
  return std::make_unique<AudioHandler>(
      std::make_unique<AudioServer>(SharedFD()),
      std::make_shared<NullAudioSink>(), std::move(default_source),
      std::move(tuner_source), stream_settings, AudioMixerSettings{});
}

void StartStream(AudioHandler& handler, uint32_t stream_id) {
  StreamControlCommand cmd(AudioCommandType::VIRTIO_SND_R_PCM_START, stream_id);
  handler.StartStream(cmd);
  EXPECT_EQ(cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
}

void ConfigureAndStart(AudioHandler& handler, uint32_t stream_id) {
  StreamSetParamsCommand params(
      stream_id, /*buffer_bytes=*/4 * k10MsBytes, /*period_bytes=*/k10MsBytes,
      /*features=*/0, kChannels,
      static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16),
      static_cast<uint8_t>(AudioStreamRate::VIRTIO_SND_PCM_RATE_48000));
  handler.SetStreamParameters(params);
  EXPECT_EQ(params.status(), AudioStatus::VIRTIO_SND_S_OK);
  StartStream(handler, stream_id);
}

// Sends one 10 ms capture buffer for `stream_id` and returns what was written.
std::vector<int16_t> Capture(AudioHandler& handler, uint32_t stream_id) {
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

// Sends one capture buffer of `size` bytes for `stream_id`, followed by guard
// bytes, and checks the guard bytes were not overwritten.
std::vector<int16_t> CaptureSized(AudioHandler& handler, uint32_t stream_id,
                                  size_t size) {
  constexpr uint8_t kGuard = 0xA5;
  constexpr size_t kGuardBytes = 4 * k10MsBytes;
  std::vector<uint8_t> shm(size + kGuardBytes, kGuard);
  AudioStatus status = AudioStatus::NOT_SET;
  RxBuffer buffer(virtio_snd_pcm_xfer{.stream_id = Le32(stream_id)}, shm.data(),
                  size,
                  [&status](AudioStatus s, uint32_t, uint32_t) { status = s; });
  handler.OnCaptureBuffer(std::move(buffer));
  EXPECT_EQ(status, AudioStatus::VIRTIO_SND_S_OK);
  for (size_t i = size; i < shm.size(); ++i) {
    EXPECT_EQ(shm[i], kGuard) << "wrote past the buffer at offset " << i;
  }

  std::vector<int16_t> samples(size / sizeof(int16_t));
  std::memcpy(samples.data(), shm.data(), size);
  return samples;
}

TEST(AudioHandlerCaptureTest, LeftoverLargerThanBufferStaysInBounds) {
  std::shared_ptr<FakeAudioSource> default_source =
      std::make_shared<FakeAudioSource>(kDefaultSample);
  std::unique_ptr<AudioHandler> handler =
      CreateHandler(default_source, StreamSettings(/*virtual_tuner=*/false));
  ConfigureAndStart(*handler, kFirstCaptureStreamId);

  // 15 ms: one direct 10 ms read plus 5 ms from the holding buffer, leaving
  // 5 ms (960 bytes) behind.
  const size_t first = k10MsBytes * 3 / 2;
  EXPECT_EQ(CaptureSized(*handler, kFirstCaptureStreamId, first),
            std::vector<int16_t>(first / sizeof(int16_t), kDefaultSample));

  // A buffer smaller than the 960 byte leftover must be filled from the
  // leftover only, without writing past its end.
  const size_t small = k10MsBytes / 6;  // 320 bytes
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(CaptureSized(*handler, kFirstCaptureStreamId, small),
              std::vector<int16_t>(small / sizeof(int16_t), kDefaultSample));
  }
}

TEST(AudioHandlerCaptureTest, SignedS16CaptureVolumePreservesSign) {
  constexpr int16_t kNegativeSample = -10000;
  constexpr AudioStreamSettings::VolumeControl kVolume = {
      .min = 0, .max = 100, .step = 1};
  const std::vector<AudioStreamSettings> settings = {
      {
          .id = 0,
          .direction = AudioStreamSettings::Direction::Capture,
          .master_volume_control = kVolume,
      },
  };
  const std::shared_ptr<FakeAudioSource> source =
      std::make_shared<FakeAudioSource>(kNegativeSample);
  const std::unique_ptr<AudioHandler> handler = CreateHandler(source, settings);
  ConfigureAndStart(*handler, kFirstCaptureStreamId);

  virtio_snd_ctl_value val{};
  val.value.integer[0] = Le32(50);
  ControlCommand write_vol(AudioCommandType::VIRTIO_SND_R_CTL_WRITE, 0, &val);
  handler->OnControlCommand(write_vol);
  ASSERT_EQ(write_vol.status(), AudioStatus::VIRTIO_SND_S_OK);

  EXPECT_EQ(Capture(*handler, kFirstCaptureStreamId),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, -5000));
}

TEST(AudioHandlerCaptureTest, MutedAndErrorSub10MsClearHoldingBuffer) {
  const std::shared_ptr<FakeAudioSource> source =
      std::make_shared<FakeAudioSource>(kDefaultSample);
  source->set_muted(true);
  const std::unique_ptr<AudioHandler> handler =
      CreateHandler(source, StreamSettings(/*virtual_tuner=*/false));
  ConfigureAndStart(*handler, kFirstCaptureStreamId);

  const size_t small = k10MsBytes / 5;  // 2 ms (384 bytes)
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(CaptureSized(*handler, kFirstCaptureStreamId, small),
              std::vector<int16_t>(small / sizeof(int16_t), 0));
  }

  source->set_muted(false);
  EXPECT_EQ(CaptureSized(*handler, kFirstCaptureStreamId, small),
            std::vector<int16_t>(small / sizeof(int16_t), kDefaultSample));

  // Clear holding buffer on StopStream so subsequent capture starts fresh.
  StreamControlCommand stop_cmd(AudioCommandType::VIRTIO_SND_R_PCM_STOP,
                                kFirstCaptureStreamId);
  handler->StopStream(stop_cmd);
  ASSERT_EQ(stop_cmd.status(), AudioStatus::VIRTIO_SND_S_OK);
  StartStream(*handler, kFirstCaptureStreamId);

  source->set_fail(true);
  EXPECT_EQ(CaptureSized(*handler, kFirstCaptureStreamId, small),
            std::vector<int16_t>(small / sizeof(int16_t), 0));
}

TEST(AudioHandlerCaptureTest, OutOfBoundsStreamIdReturnsBadMsg) {
  const std::unique_ptr<AudioHandler> handler =
      CreateHandler(std::make_shared<FakeAudioSource>(kDefaultSample),
                    StreamSettings(/*virtual_tuner=*/false));
  std::vector<uint8_t> shm(k10MsBytes, 0);
  AudioStatus status = AudioStatus::NOT_SET;
  RxBuffer buffer(virtio_snd_pcm_xfer{.stream_id = Le32(999)}, shm.data(),
                  shm.size(),
                  [&status](AudioStatus s, uint32_t, uint32_t) { status = s; });
  handler->OnCaptureBuffer(std::move(buffer));
  EXPECT_EQ(status, AudioStatus::VIRTIO_SND_S_BAD_MSG);
}

TEST(AudioHandlerRoutingTest, TunerStreamUsesTunerSource) {
  std::shared_ptr<FakeAudioSource> default_source =
      std::make_shared<FakeAudioSource>(kDefaultSample);
  std::shared_ptr<FakeAudioSource> tuner_source =
      std::make_shared<FakeAudioSource>(kTunerSample);
  std::unique_ptr<AudioHandler> handler = CreateHandler(
      default_source, tuner_source, StreamSettings(/*virtual_tuner=*/true));
  ConfigureAndStart(*handler, kFirstCaptureStreamId);
  ConfigureAndStart(*handler, kSecondCaptureStreamId);

  EXPECT_EQ(Capture(*handler, kSecondCaptureStreamId),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, kTunerSample));
  EXPECT_EQ(tuner_source->pull_count(), 1);
  EXPECT_EQ(default_source->pull_count(), 0);

  EXPECT_EQ(Capture(*handler, kFirstCaptureStreamId),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, kDefaultSample));
  EXPECT_EQ(default_source->pull_count(), 1);
  EXPECT_EQ(tuner_source->pull_count(), 1);
}

TEST(AudioHandlerRoutingTest, WithoutTunerAllCaptureStreamsUseDefaultSource) {
  std::shared_ptr<FakeAudioSource> default_source =
      std::make_shared<FakeAudioSource>(kDefaultSample);
  std::unique_ptr<AudioHandler> handler =
      CreateHandler(default_source, StreamSettings(/*virtual_tuner=*/false));
  ConfigureAndStart(*handler, kSecondCaptureStreamId);

  EXPECT_EQ(Capture(*handler, kSecondCaptureStreamId),
            std::vector<int16_t>(kSamplesPer10Ms * kChannels, kDefaultSample));
  EXPECT_EQ(default_source->pull_count(), 1);
}

TEST(AudioHandlerRoutingTest, StartStreamResetsOnlyThatStreamsSource) {
  std::shared_ptr<FakeAudioSource> default_source =
      std::make_shared<FakeAudioSource>(kDefaultSample);
  std::shared_ptr<FakeAudioSource> tuner_source =
      std::make_shared<FakeAudioSource>(kTunerSample);
  std::unique_ptr<AudioHandler> handler = CreateHandler(
      default_source, tuner_source, StreamSettings(/*virtual_tuner=*/true));

  StartStream(*handler, kSecondCaptureStreamId);
  EXPECT_EQ(tuner_source->reset_count(), 1);
  EXPECT_EQ(default_source->reset_count(), 0);

  StartStream(*handler, kFirstCaptureStreamId);
  EXPECT_EQ(default_source->reset_count(), 1);
  EXPECT_EQ(tuner_source->reset_count(), 1);

  // Playback streams have no capture source to reset.
  StartStream(*handler, kPlaybackStreamId);
  EXPECT_EQ(default_source->reset_count(), 1);
  EXPECT_EQ(tuner_source->reset_count(), 1);
}

TEST(AudioHandlerRoutingDeathTest, RejectsTunerStreamWithoutTunerSource) {
  EXPECT_DEATH(CreateHandler(std::make_shared<FakeAudioSource>(kDefaultSample),
                             StreamSettings(/*virtual_tuner=*/true)),
               "no virtual tuner source was given");
}

TEST(AudioHandlerRoutingDeathTest, RejectsPlaybackTunerStream) {
  const std::vector<AudioStreamSettings> stream_settings = {
      {.id = 0,
       .direction = AudioStreamSettings::Direction::Playback,
       .virtual_tuner = true},
  };
  EXPECT_DEATH(CreateHandler(std::make_shared<FakeAudioSource>(kDefaultSample),
                             std::make_shared<FakeAudioSource>(kTunerSample),
                             stream_settings),
               "must be a capture stream");
}

}  // namespace
}  // namespace cuttlefish
