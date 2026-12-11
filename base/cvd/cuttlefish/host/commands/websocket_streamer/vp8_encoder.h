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

#pragma once

#include <stdint.h>

#include <functional>
#include <string_view>
#include <vector>

#include "vpx/vpx_encoder.h"

#include "cuttlefish/host/commands/websocket_streamer/frame.h"
#include "cuttlefish/host/commands/websocket_streamer/protocol.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish::websocket_streamer {

// Encodes frames as VP8 for real time streaming.
class Vp8Encoder {
 public:
  Vp8Encoder() = default;
  Vp8Encoder(const Vp8Encoder&) = delete;
  Vp8Encoder& operator=(const Vp8Encoder&) = delete;
  ~Vp8Encoder();

  // Encodes the frame and passes every resulting packet to `on_packet`. The
  // encoder is set up again when the frame size changes, which always
  // produces a keyframe.
  Result<void> Encode(
      const Frame& frame, uint32_t bitrate_kbps, bool force_keyframe,
      const std::function<void(PacketType, std::string_view)>& on_packet);

 private:
  // Sets up config_ and context_ for real time streaming: no lookahead, a
  // constant bitrate with a small rate control buffer, and speed over quality.
  Result<void> Init(int width, int height, uint32_t bitrate_kbps);
  void Destroy();

  vpx_codec_ctx_t context_{};
  vpx_codec_enc_cfg_t config_{};
  bool initialized_ = false;
  int64_t frame_count_ = 0;
  std::vector<uint8_t> yuv_buffer_;
};

}  // namespace cuttlefish::websocket_streamer
