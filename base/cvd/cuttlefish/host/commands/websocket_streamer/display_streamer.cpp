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
#include <chrono>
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
#include "api/environment/environment_factory.h"
#include "api/make_ref_counted.h"
#include "api/video/encoded_image.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_codec_type.h"
#include "api/video/video_frame.h"
#include "api/video/video_frame_type.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_codec.h"
#include "api/video_codecs/video_encoder.h"
#include "api/video_codecs/video_encoder_factory.h"
#include "drm/drm_fourcc.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_buf.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/websocket_streamer/protocol.h"
#include "cuttlefish/host/frontend/webrtc/cvd_abgr_video_frame_buffer.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/abgr_buffer.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/composite_encoder_factory.h"
#include "cuttlefish/host/libs/display_server/display_server_frame_source.h"
#include "cuttlefish/host/libs/screen_connector/video_frame_buffer.h"
#include "cuttlefish/host/libs/wayland/wayland_server_callbacks.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish::websocket_streamer {
namespace {

constexpr int kMaxFramerate = 60;
// VP8 can't encode larger frames
constexpr int kMaxFrameSize = 16383;
constexpr int kRtpTicksPerMs = 90;
// The encoder threads are limited to the threads of this many cores
constexpr int kEncoderCores = 2;
// Encoded frames aren't split into RTP packets, so there is no real limit
constexpr size_t kMaxPayloadSize = 1 << 20;

Result<void> CheckFrame(const VideoFrameBuffer& frame) {
  const int width = frame.width();
  const int height = frame.height();
  CF_EXPECTF(width > 0 && height > 0 && width <= kMaxFrameSize &&
                 height <= kMaxFrameSize,
             "Invalid frame dimensions: {}x{}", width, height);
  const uint32_t format = frame.PixelFormat();
  CF_EXPECTF(format == DRM_FORMAT_ARGB8888 || format == DRM_FORMAT_XRGB8888 ||
                 format == DRM_FORMAT_ABGR8888 || format == DRM_FORMAT_XBGR8888,
             "Unsupported fourcc format: {}", format);
  CF_EXPECTF(frame.Stride() >= width * 4, "Stride {} is too small for width {}",
             frame.Stride(), width);
  return {};
}

void SetEncoderBitrate(webrtc::VideoEncoder& encoder, uint32_t bitrate_kbps) {
  webrtc::VideoBitrateAllocation allocation;
  allocation.SetBitrate(0, 0, bitrate_kbps * 1000);
  encoder.SetRates(
      webrtc::VideoEncoder::RateControlParameters(allocation, kMaxFramerate));
}

// Creates a VP8 encoder for real time streaming of frames of the given size
Result<std::unique_ptr<webrtc::VideoEncoder>> CreateEncoder(
    webrtc::VideoEncoderFactory& factory,
    webrtc::EncodedImageCallback& callback, int width, int height,
    uint32_t bitrate_kbps) {
  std::unique_ptr<webrtc::VideoEncoder> encoder = factory.Create(
      webrtc::CreateEnvironment(), webrtc::SdpVideoFormat("VP8"));
  CF_EXPECT(encoder != nullptr, "No encoder provider can create a VP8 encoder");
  CF_EXPECT_EQ(encoder->RegisterEncodeCompleteCallback(&callback),
               WEBRTC_VIDEO_CODEC_OK);

  webrtc::VideoCodec codec{};
  codec.codecType = webrtc::kVideoCodecVP8;
  codec.width = width;
  codec.height = height;
  codec.startBitrate = bitrate_kbps;
  codec.minBitrate = kMinBitrateKbps;
  codec.maxBitrate = kMaxBitrateKbps;
  codec.maxFramerate = kMaxFramerate;
  codec.active = true;
  codec.qpMax = 56;
  codec.mode = webrtc::VideoCodecMode::kRealtimeVideo;
  // Frames are only sent to the client when the encoder produces them, so
  // dropping them only adds latency to the stream.
  codec.SetFrameDropEnabled(false);
  *codec.VP8() = webrtc::VideoEncoder::GetDefaultVp8Settings();
  codec.VP8()->SetNumberOfTemporalLayers(1);
  // A keyframe every second, so that the stream recovers from lost frames
  codec.VP8()->keyFrameInterval = kMaxFramerate;

  const webrtc::VideoEncoder::Settings settings(
      webrtc::VideoEncoder::Capabilities(/* loss_notification= */ false),
      kEncoderCores, kMaxPayloadSize);
  const int init_result = encoder->InitEncode(&codec, settings);
  if (init_result != WEBRTC_VIDEO_CODEC_OK) {
    encoder->RegisterEncodeCompleteCallback(nullptr);
    return CF_ERRF("Failed to initialize the VP8 encoder for {}x{}: {}", width,
                   height, init_result);
  }
  SetEncoderBitrate(*encoder, bitrate_kbps);
  return encoder;
}

}  // namespace

// Also receives the frames encoded by its encoder, which encodes synchronously.
struct DisplayStreamer::DisplayState : public webrtc::EncodedImageCallback {
  ~DisplayState() override {
    if (encoder) {
      encoder->RegisterEncodeCompleteCallback(nullptr);
      encoder->Release();
    }
  }

  // webrtc::EncodedImageCallback
  Result OnEncodedImage(
      const webrtc::EncodedImage& image,
      const webrtc::CodecSpecificInfo* /* codec_specific_info */) override {
    if (!on_packet) {
      LOG(ERROR) << "Dropping a frame encoded outside of EncodeFrame";
      return Result(Result::ERROR_SEND_FAILED);
    }
    const PacketType type =
        image.IsKey() ? PacketType::kVp8Keyframe : PacketType::kVp8Delta;
    on_packet(type,
              std::string_view(reinterpret_cast<const char*>(image.data()),
                               image.size()));
    return Result(Result::OK);
  }
  void OnFrameDropped(uint32_t /* rtp_timestamp */, int /* spatial_id */,
                      bool /* is_end_of_temporal_unit */) override {
    VLOG(1) << "The encoder dropped a frame";
  }

  uint32_t target_bitrate_kbps = kDefaultBitrateKbps;
  bool force_keyframe = true;
  // Frames not encoded yet
  std::shared_ptr<VideoFrameBuffer> pending_frame;
  // Newest frame, encoded again when the client asks for a keyframe
  std::shared_ptr<VideoFrameBuffer> last_frame;

  // The fields below are only used on the encoder thread.
  std::unique_ptr<webrtc::VideoEncoder> encoder;
  int encoder_width = 0;
  int encoder_height = 0;
  uint32_t encoder_bitrate_kbps = 0;
  std::chrono::steady_clock::time_point first_frame_time;
  int64_t last_rtp_ticks = -1;
  uint32_t sequence_number = 0;
  // Receives the encoded frames while EncodeFrame runs
  std::function<void(PacketType, std::string_view)> on_packet;
};

struct DisplayStreamer::ControlPacket {
  PacketType type;
  uint8_t display_id;
  std::string payload;
};

DisplayStreamer::DisplayStreamer(SharedFD server_socket,
                                 std::string display_server_socket_path)
    : server_socket_(std::move(server_socket)),
      display_server_socket_path_(std::move(display_server_socket_path)),
      encoder_factory_(webrtc_streaming::CreateCompositeEncoderFactory()) {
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
  std::shared_ptr<VideoFrameBuffer> frame =
      std::make_shared<CvdAbgrVideoFrameBuffer>(
          static_cast<int>(width), static_cast<int>(height), fourcc_format,
          static_cast<int>(stride_bytes), pixels);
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
    std::shared_ptr<VideoFrameBuffer> frame;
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
      Result<void> encoded =
          EncodeFrame(client, job.display_number, *job.display, job.frame,
                      job.force_keyframe, job.bitrate_kbps);
      if (!encoded.has_value()) {
        LOG(ERROR) << "Failed to encode display " << job.display_number << ": "
                   << encoded.error();
      }
    }
  }
}

Result<void> DisplayStreamer::EncodeFrame(
    SharedFD& client, uint32_t display_number, DisplayState& display,
    std::shared_ptr<VideoFrameBuffer> frame, bool force_keyframe,
    uint32_t bitrate_kbps) {
  CF_EXPECT(CheckFrame(*frame));
  const int width = frame->width();
  const int height = frame->height();
  if (!display.encoder || display.encoder_width != width ||
      display.encoder_height != height) {
    // The new encoder starts with a keyframe.
    display.encoder.reset();
    display.encoder = CF_EXPECT(
        CreateEncoder(*encoder_factory_, display, width, height, bitrate_kbps));
    display.encoder_width = width;
    display.encoder_height = height;
    display.encoder_bitrate_kbps = bitrate_kbps;
  } else if (display.encoder_bitrate_kbps != bitrate_kbps) {
    SetEncoderBitrate(*display.encoder, bitrate_kbps);
    display.encoder_bitrate_kbps = bitrate_kbps;
  }

  // The encoders use the RTP timestamps to pace the stream, so they have to
  // increase.
  const std::chrono::steady_clock::time_point now =
      std::chrono::steady_clock::now();
  if (display.last_rtp_ticks < 0) {
    display.first_frame_time = now;
  }
  const int64_t elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          now - display.first_frame_time)
          .count();
  display.last_rtp_ticks =
      std::max(elapsed_ms * kRtpTicksPerMs, display.last_rtp_ticks + 1);

  const webrtc::VideoFrame video_frame =
      webrtc::VideoFrame::Builder()
          .set_video_frame_buffer(
              webrtc::make_ref_counted<AbgrBuffer>(std::move(frame)))
          .set_rtp_timestamp(static_cast<uint32_t>(display.last_rtp_ticks))
          .set_timestamp_ms(elapsed_ms)
          .build();
  const std::vector<webrtc::VideoFrameType> frame_types = {
      force_keyframe ? webrtc::VideoFrameType::kVideoFrameKey
                     : webrtc::VideoFrameType::kVideoFrameDelta,
  };
  display.on_packet = [this, &client, &display, display_number](
                          PacketType type, std::string_view payload) {
    SendPacket(client, type, static_cast<uint8_t>(display_number),
               ++display.sequence_number, payload);
  };
  const int encode_result = display.encoder->Encode(video_frame, &frame_types);
  display.on_packet = nullptr;
  CF_EXPECTF(encode_result == WEBRTC_VIDEO_CODEC_OK,
             "Failed to encode a frame: {}", encode_result);
  return {};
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
