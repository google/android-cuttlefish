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

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "cuttlefish/host/frontend/webrtc/audio_mixer.h"
#include "cuttlefish/host/frontend/webrtc/audio_settings.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/audio_source.h"
#include "cuttlefish/host/frontend/webrtc/libdevice/audio_sink.h"
#include "cuttlefish/host/libs/audio_connector/server.h"

namespace cuttlefish {

class AudioTap;

class AudioHandler : public AudioServerExecutor {
  struct StreamDesc {
    std::mutex mtx;
    std::vector<uint8_t> holding_buffer;
    uint32_t sample_rate = 0;
    uint32_t pcm_device_id = 0;
    uint8_t format = 0;
    uint8_t bits_per_sample = 0;
    uint8_t channels = 0;
    bool active = false;
    bool is_virtual_tuner = false;

    // Controls
    struct Volume {
      uint32_t min = 0;
      uint32_t max = 1;
      uint32_t current = max;

      float GetCurrentVolumeLevel() {
        return static_cast<float>(current - min) /
               static_cast<float>(max - min);
      };
    };
    Volume volume;
    bool muted = false;
    bool ducked = false;
    float fade = 0.0f;
    float balance = 0.0f;
  };

  struct ControlDesc {
    enum class Type {
      Mute,
      Volume,
      Duck,
      Fade,
      Balance,
    };

    Type type = Type::Mute;
    // When true (standard ALSA "* Switch" controls), value 1 means unmuted and
    // 0 means muted. When false (legacy "* Mute" controls), 1 means muted.
    bool alsa_switch_polarity = false;
    std::vector<size_t> stream_ids;
  };

 public:
  AudioHandler(std::unique_ptr<AudioServer> audio_server,
               std::shared_ptr<webrtc_streaming::AudioSink> audio_sink,
               std::shared_ptr<webrtc_streaming::AudioSource> audio_source,
               const std::vector<AudioStreamSettings>& stream_settings,
               const AudioMixerSettings& mixer_settings,
               std::string tap_dir = "");
  // Feeds the capture stream marked `virtual_tuner` from `virtual_tuner_source`
  // instead of `audio_source`.
  AudioHandler(
      std::unique_ptr<AudioServer> audio_server,
      std::shared_ptr<webrtc_streaming::AudioSink> audio_sink,
      std::shared_ptr<webrtc_streaming::AudioSource> audio_source,
      std::shared_ptr<webrtc_streaming::AudioSource> virtual_tuner_source,
      const std::vector<AudioStreamSettings>& stream_settings,
      const AudioMixerSettings& mixer_settings, std::string tap_dir = "");
  ~AudioHandler() override;

  void Start();

  // AudioServerExecutor implementation
  void StreamsInfo(StreamInfoCommand& cmd) override;
  void SetStreamParameters(StreamSetParamsCommand& cmd) override;
  void PrepareStream(StreamControlCommand& cmd) override;
  void ReleaseStream(StreamControlCommand& cmd) override;
  void StartStream(StreamControlCommand& cmd) override;
  void StopStream(StreamControlCommand& cmd) override;
  void ChmapsInfo(ChmapInfoCommand& cmd) override;
  void JacksInfo(JackInfoCommand& cmd) override;
  void ControlsInfo(ControlInfoCommand& cmd) override;
  void OnControlCommand(ControlCommand& cmd) override;

  void OnPlaybackBuffer(TxBuffer buffer) override;
  void OnCaptureBuffer(RxBuffer buffer) override;

 private:
  [[noreturn]] void Loop();
  bool IsCapture(uint32_t stream_id) const;

  AudioStatus HandleControlMute(ControlCommand& cmd);
  AudioStatus HandleControlVolume(ControlCommand& cmd);
  AudioStatus HandleControlDuck(ControlCommand& cmd);
  AudioStatus HandleControlFadeBalance(ControlCommand& cmd);

  std::unique_ptr<AudioServer> audio_server_;
  std::thread server_thread_;
  // Indexed like `streams_`; null for playback streams.
  std::vector<std::shared_ptr<webrtc_streaming::AudioSource>> capture_sources_;
  std::vector<virtio_snd_pcm_info> streams_;
  std::vector<StreamDesc> stream_descs_ = {};
  std::vector<virtio_snd_chmap_info> chmaps_;
  std::vector<virtio_snd_ctl_info> controls_;
  std::vector<ControlDesc> controls_to_streams_map_;
  std::unique_ptr<AudioMixer> audio_mixer_;
  std::unique_ptr<AudioTap> audio_tap_;
};
}  // namespace cuttlefish
