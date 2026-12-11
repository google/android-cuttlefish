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

#include "cuttlefish/host/commands/websocket_streamer/display_streamer.h"

#include <endian.h>
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>  // IWYU pragma: keep: SHUT_RDWR
#include <sys/types.h>   // IWYU pragma: keep

#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_buf.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/websocket_streamer/frame.h"
#include "cuttlefish/host/commands/websocket_streamer/protocol.h"
#include "cuttlefish/host/commands/websocket_streamer/vp8_encoder.h"
#include "cuttlefish/host/libs/display_server/display_server_frame_source.h"
#include "cuttlefish/host/libs/display_server/protocol.h"
#include "cuttlefish/host/libs/wayland/wayland_server_callbacks.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish::websocket_streamer {

struct DisplayStreamer::DisplayState {
  uint32_t target_bitrate_kbps = kDefaultBitrateKbps;
  bool force_keyframe = true;
  // Frames not encoded yet
  std::shared_ptr<Frame> pending_frame;
  // Newest frame, encoded again when the client asks for a keyframe
  std::shared_ptr<Frame> last_frame;

  // The fields below are only used on the encoder thread.
  Vp8Encoder encoder;
  uint32_t sequence_number = 0;
};

struct DisplayStreamer::ControlPacket {
  PacketType type;
  uint8_t display_id;
  std::string payload;
};

DisplayStreamer::DisplayStreamer(SharedFD server_socket,
                                 std::string display_server_socket_path)
    : server_socket_(std::move(server_socket)),
      display_server_socket_path_(std::move(display_server_socket_path)) {
  encoder_thread_ = std::thread([this]() { EncoderLoop(); });
}

DisplayStreamer::~DisplayStreamer() {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    stopping_ = true;
  }
  state_cv_.notify_all();
  encoder_thread_.join();
  DisconnectClient();
}

void DisplayStreamer::ServerLoop() {
  while (true) {
    std::vector<PollSharedFd> fds = {
        // NOLINTNEXTLINE(misc-include-cleaner): <poll.h>
        {.fd = server_socket_, .events = POLLIN},
    };
    if (client_->IsOpen()) {
      fds.push_back({.fd = client_,
                     // NOLINTNEXTLINE(misc-include-cleaner): <poll.h>
                     .events = POLLIN | POLLRDHUP | POLLHUP | POLLERR});
    }
    if (SharedFD::Poll(fds, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      LOG(ERROR) << "Failed to poll the streamer sockets: " << StrError();
      return;
    }
    if (fds[0].revents & POLLIN) {
      AcceptClient();
      continue;
    }
    if (fds.size() < 2) {
      continue;
    }
    if (fds[1].revents & (POLLRDHUP | POLLHUP | POLLERR)) {
      DisconnectClient();
    } else if (fds[1].revents & POLLIN) {
      ReadCommand();
    }
  }
}

void DisplayStreamer::AcceptClient() {
  Result<Fd, int> accepted = Fd::Accept(*server_socket_);
  if (!accepted.has_value()) {
    LOG(ERROR) << "Failed to accept a client: "
               << StrError(accepted.error().Value());
    return;
  }
  SharedFD client = std::move(*accepted);
  DisconnectClient();
  client_ = std::move(client);
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    encoder_client_ = client_;
  }

  Result<std::unique_ptr<display_server::DisplayServerFrameSource>>
      frame_source = display_server::DisplayServerFrameSource::Create(
          display_server_socket_path_);
  if (!frame_source.has_value()) {
    LOG(ERROR) << "Failed to subscribe to the display server: "
               << frame_source.error();
    DisconnectClient();
    return;
  }
  frame_source_ = std::move(*frame_source);
  frame_source_->SetDisplayEventCallback(
      [this](const DisplayEvent& event) { OnDisplayEvent(event); });
  frame_source_->SetFrameCallback(
      std::bind_front(&DisplayStreamer::OnFrame, this));
}

void DisplayStreamer::DisconnectClient() {
  if (client_->IsOpen()) {
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/socket.h>
    client_->Shutdown(SHUT_RDWR);
  }
  client_ = SharedFD();
  frame_source_.reset();
  std::lock_guard<std::mutex> lock(state_mutex_);
  encoder_client_ = SharedFD();
  displays_.clear();
  control_packets_.clear();
}

void DisplayStreamer::ReadCommand() {
  Command command = {};
  // NOLINTNEXTLINE(misc-include-cleaner)
  const ssize_t read = ReadExactBinary(client_, &command);
  if (read != static_cast<ssize_t>(sizeof(command))) {
    if (read < 0) {
      LOG(ERROR) << "Failed to read from the client: " << client_->StrError();
    }
    DisconnectClient();
    return;
  }
  HandleCommand(command);
}

void DisplayStreamer::HandleCommand(const Command& command) {
  const uint32_t type = be32toh(static_cast<uint32_t>(command.type));
  const uint32_t display_number = be32toh(command.display_number);
  if (display_number > kMaxDisplayNumber) {
    LOG(ERROR) << "Invalid display " << display_number << " in command "
               << type;
    return;
  }
  switch (static_cast<CommandType>(type)) {
    case CommandType::kStartDisplay:
      StartDisplay(display_number);
      return;
    case CommandType::kStopDisplay:
      StopDisplay(display_number);
      return;
    case CommandType::kRequestKeyframe:
      RequestKeyframe(display_number);
      return;
    case CommandType::kSetBitrate:
      SetBitrate(display_number, be32toh(command.set_bitrate.bitrate_kbps));
      return;
  }
  LOG(WARNING) << "Ignoring unknown command type " << type;
}

void DisplayStreamer::StartDisplay(uint32_t display_number) {
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (displays_.contains(display_number)) {
      return;
    }
    displays_.emplace(display_number, std::make_shared<DisplayState>());
  }
  LOG(INFO) << "Started streaming display " << display_number;
  if (frame_source_) {
    frame_source_->SetFrameCallback(
        std::bind_front(&DisplayStreamer::OnFrame, this));
  }
}

void DisplayStreamer::StopDisplay(uint32_t display_number) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (displays_.erase(display_number) > 0) {
    LOG(INFO) << "Stopped streaming display " << display_number;
  }
}

void DisplayStreamer::RequestKeyframe(uint32_t display_number) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  auto it = displays_.find(display_number);
  if (it == displays_.end()) {
    return;
  }
  DisplayState& display = *it->second;
  display.force_keyframe = true;
  if (display.last_frame) {
    display.pending_frame = display.last_frame;
    state_cv_.notify_one();
  }
}

void DisplayStreamer::SetBitrate(uint32_t display_number,
                                 uint32_t bitrate_kbps) {
  if (bitrate_kbps < kMinBitrateKbps || bitrate_kbps > kMaxBitrateKbps) {
    LOG(ERROR) << "Invalid bitrate for display " << display_number << ": "
               << bitrate_kbps << " kbps";
    return;
  }
  std::lock_guard<std::mutex> lock(state_mutex_);
  auto it = displays_.find(display_number);
  if (it == displays_.end()) {
    return;
  }
  it->second->target_bitrate_kbps = bitrate_kbps;
  LOG(INFO) << "Target bitrate of display " << display_number << " set to "
            << bitrate_kbps << " kbps";
}

void DisplayStreamer::OnDisplayEvent(const DisplayEvent& event) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (const DisplayCreatedEvent* created =
          std::get_if<DisplayCreatedEvent>(&event)) {
    if (created->display_number > kMaxDisplayNumber) {
      LOG(WARNING) << "Not streaming display " << created->display_number
                   << ", display numbers above " << kMaxDisplayNumber
                   << " aren't supported";
      return;
    }
    const DisplayAddedPayload payload = {
        .width = htobe32(created->display_width),
        .height = htobe32(created->display_height),
    };
    control_packets_.push_back(ControlPacket{
        .type = PacketType::kDisplayAdded,
        .display_id = static_cast<uint8_t>(created->display_number),
        .payload = std::string(reinterpret_cast<const char*>(&payload),
                               sizeof(payload)),
    });
  } else if (const DisplayDestroyedEvent* destroyed =
                 std::get_if<DisplayDestroyedEvent>(&event)) {
    if (destroyed->display_number > kMaxDisplayNumber) {
      return;
    }
    displays_.erase(destroyed->display_number);
    control_packets_.push_back(ControlPacket{
        .type = PacketType::kDisplayRemoved,
        .display_id = static_cast<uint8_t>(destroyed->display_number),
    });
  }
  state_cv_.notify_one();
}

void DisplayStreamer::OnFrame(uint32_t display_number, uint32_t width,
                              uint32_t height, uint32_t fourcc_format,
                              uint32_t stride_bytes, const uint8_t* pixels) {
  if (!pixels) {
    LOG(ERROR) << "Received null pixels for display " << display_number;
    return;
  }
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!displays_.contains(display_number)) {
      return;
    }
  }
  std::shared_ptr<Frame> frame = std::make_shared<Frame>(Frame{
      .info =
          display_server::FrameInfo{
              .width = width,
              .height = height,
              .fourcc_format = fourcc_format,
              .stride_bytes = stride_bytes,
          },
      .pixels = std::vector<uint8_t>(
          pixels, pixels + static_cast<size_t>(stride_bytes) * height),
  });
  std::lock_guard<std::mutex> lock(state_mutex_);
  auto it = displays_.find(display_number);
  if (it == displays_.end()) {
    return;
  }
  it->second->last_frame = frame;
  it->second->pending_frame = std::move(frame);
  state_cv_.notify_one();
}

void DisplayStreamer::EncoderLoop() {
  // A frame to encode, taken from a display under state_mutex_
  struct EncodeJob {
    uint32_t display_number;
    std::shared_ptr<DisplayState> display;
    std::shared_ptr<Frame> frame;
    bool force_keyframe;
    uint32_t bitrate_kbps;
  };
  while (true) {
    SharedFD client;
    std::vector<ControlPacket> control_packets;
    std::vector<EncodeJob> jobs;
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      state_cv_.wait(lock, [this] {
        return stopping_ || !control_packets_.empty() ||
               std::any_of(displays_.begin(), displays_.end(),
                           [](const auto& entry) {
                             return entry.second->pending_frame != nullptr;
                           });
      });
      if (stopping_) {
        return;
      }
      client = encoder_client_;
      control_packets.swap(control_packets_);
      for (const auto& [display_number, display] : displays_) {
        if (!display->pending_frame) {
          continue;
        }
        jobs.push_back(EncodeJob{
            .display_number = display_number,
            .display = display,
            .frame = std::move(display->pending_frame),
            .force_keyframe = std::exchange(display->force_keyframe, false),
            .bitrate_kbps = display->target_bitrate_kbps,
        });
      }
    }
    for (const ControlPacket& packet : control_packets) {
      SendPacket(client, packet.type, packet.display_id, 0, packet.payload);
    }
    for (const EncodeJob& job : jobs) {
      Result<void> encoded = job.display->encoder.Encode(
          *job.frame, job.bitrate_kbps, job.force_keyframe,
          [this, &client, &job](PacketType type, std::string_view payload) {
            SendPacket(client, type, static_cast<uint8_t>(job.display_number),
                       ++job.display->sequence_number, payload);
          });
      if (!encoded.has_value()) {
        LOG(ERROR) << "Failed to encode display " << job.display_number << ": "
                   << encoded.error();
      }
    }
  }
}

void DisplayStreamer::SendPacket(SharedFD& client, PacketType type,
                                 uint8_t display_id, uint32_t sequence_number,
                                 std::string_view payload) {
  if (!client->IsOpen()) {
    return;
  }
  const PacketHeader header =
      MakePacketHeader(type, display_id, sequence_number, payload.size());
  const std::string_view header_bytes(reinterpret_cast<const char*>(&header),
                                      sizeof(header));
  if (!SendAll(client, header_bytes) || !SendAll(client, payload)) {
    LOG(ERROR) << "Failed to send a packet to the client: "
               << client->StrError();
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/socket.h>
    client->Shutdown(SHUT_RDWR);
    client = SharedFD();
  }
}

}  // namespace cuttlefish::websocket_streamer
