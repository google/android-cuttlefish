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

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "api/video_codecs/video_encoder_factory.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/websocket_streamer/protocol.h"
#include "cuttlefish/host/libs/display_server/display_server_frame_source.h"
#include "cuttlefish/host/libs/screen_connector/video_frame_buffer.h"
#include "cuttlefish/host/libs/wayland/wayland_server_callbacks.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish::websocket_streamer {

// Serves the VP8 streams of the displays to a single client, the operator.
//
// The frames are encoded by the encoders of the WebRTC streamer's encoder
// providers (see webrtc/libcommon/composite_encoder_factory.h), and take the
// same path to them as in the WebRTC streamer.
class DisplayStreamer {
 public:
  DisplayStreamer(SharedFD server_socket,
                  std::string display_server_socket_path);
  DisplayStreamer(const DisplayStreamer&) = delete;
  DisplayStreamer& operator=(const DisplayStreamer&) = delete;
  ~DisplayStreamer();

  // Handles the client and its commands. Only returns on error.
  void ServerLoop();

 private:
  // State of a display the client streams
  struct DisplayState;
  // A packet without frame data waiting to be sent to the client
  struct ControlPacket;

  void AcceptClient();
  void DisconnectClient();
  void ReadCommand();
  void HandleCommand(const Command& command);
  void StartDisplay(uint32_t display_number);
  void StopDisplay(uint32_t display_number);
  void RequestKeyframe(uint32_t display_number);
  void SetBitrate(uint32_t display_number, uint32_t bitrate_kbps);

  void OnDisplayEvent(const DisplayEvent& event);
  void OnFrame(uint32_t display_number, uint32_t width, uint32_t height,
               uint32_t fourcc_format, uint32_t stride_bytes,
               const uint8_t* pixels);

  void EncoderLoop();
  // Encodes the frame of the display and sends the result to the client
  Result<void> EncodeFrame(SharedFD& client, uint32_t display_number,
                           DisplayState& display,
                           std::shared_ptr<VideoFrameBuffer> frame,
                           bool force_keyframe, uint32_t bitrate_kbps);
  void SendPacket(SharedFD& client, PacketType type, uint8_t display_id,
                  uint32_t sequence_number, std::string_view payload);

  SharedFD server_socket_;
  const std::string display_server_socket_path_;

  // Handles only one client (operator)
  SharedFD client_;
  std::unique_ptr<display_server::DisplayServerFrameSource> frame_source_;

  std::mutex state_mutex_;
  std::condition_variable state_cv_;
  bool stopping_ = false;
  SharedFD encoder_client_;
  std::map<uint32_t, std::shared_ptr<DisplayState>> displays_;
  std::vector<ControlPacket> control_packets_;

  // Only used on the encoder thread
  std::unique_ptr<webrtc::VideoEncoderFactory> encoder_factory_;
  std::thread encoder_thread_;
};

}  // namespace cuttlefish::websocket_streamer
