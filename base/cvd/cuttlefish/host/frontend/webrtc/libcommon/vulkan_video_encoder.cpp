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

#include "cuttlefish/host/frontend/webrtc/libcommon/vulkan_video_encoder.h"

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "api/scoped_refptr.h"
#include "api/video/encoded_image.h"
#include "api/video/render_resolution.h"
#include "api/video/video_bitrate_allocation.h"
#include "api/video/video_content_type.h"
#include "api/video/video_frame.h"
#include "api/video/video_frame_buffer.h"
#include "api/video/video_frame_type.h"
#include "api/video/video_rotation.h"
#include "api/video/video_timing.h"
#include "api/video_codecs/sdp_video_format.h"
#include "api/video_codecs/video_codec.h"
#include "api/video_codecs/video_encoder.h"
#include "modules/video_coding/include/video_codec_interface.h"
#include "modules/video_coding/include/video_error_codes.h"
#include "modules/video_coding/svc/scalable_video_controller.h"
#include "modules/video_coding/svc/scalable_video_controller_no_layering.h"

#include "cuttlefish/host/frontend/webrtc/libcommon/abgr_buffer.h"
#include "cuttlefish/host/frontend/webrtc/libcommon/vulkan_encoder_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_encode_session.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr size_t kRgbaBytesPerPixel = 4;
constexpr double kMinFramerateFps = 1.0;
constexpr double kMaxFramerateFps = 1000.0;

struct FrameSource {
  std::span<const uint8_t> pixels;
  uint32_t source_stride_pixels = 0;
  uint32_t drm_format = 0;
};

int32_t ClampBitrateBps(uint64_t requested_bps, int32_t min_bps,
                        int32_t max_bps) {
  const uint64_t lo = static_cast<uint64_t>(std::max<int32_t>(1, min_bps));
  const uint64_t hi = std::max<uint64_t>(
      lo, static_cast<uint64_t>(std::max<int32_t>(1, max_bps)));
  return static_cast<int32_t>(std::clamp(requested_bps, lo, hi));
}

// Reads the frame geometry, pixel span, and DRM fourcc format out of a native
// buffer.
Result<FrameSource> ReadFrameSource(const webrtc::VideoFrame& frame,
                                    uint32_t width, uint32_t height) {
  const webrtc::scoped_refptr<webrtc::VideoFrameBuffer> buffer =
      frame.video_frame_buffer();
  CF_EXPECT(buffer != nullptr, "VideoFrame has null buffer");
  CF_EXPECTF(buffer->type() == webrtc::VideoFrameBuffer::Type::kNative,
             "Non-native buffer type: {}", static_cast<int>(buffer->type()));

  const AbgrBuffer* const rgba_buffer =
      dynamic_cast<const AbgrBuffer*>(buffer.get());
  CF_EXPECT(rgba_buffer != nullptr,
            "Native VideoFrameBuffer is not an AbgrBuffer");

  const uint8_t* const pixels = rgba_buffer->Data();
  CF_EXPECT(pixels != nullptr, "Frame has no pixel data");

  const int raw_stride = rgba_buffer->Stride();
  CF_EXPECT_GT(raw_stride, 0, "Frame stride must be positive");
  const size_t source_stride = static_cast<size_t>(raw_stride);
  const size_t min_row_bytes = static_cast<size_t>(width) * kRgbaBytesPerPixel;
  CF_EXPECT_GE(
      source_stride, min_row_bytes,
      "Frame stride " << source_stride << " is smaller than visible row width");
  // The converter takes the stride in pixels, so a row has to start on a pixel
  // boundary.
  CF_EXPECT_EQ(
      source_stride % kRgbaBytesPerPixel, 0u,
      "Frame stride " << source_stride << " is not a whole pixel count");

  const size_t data_size = rgba_buffer->DataSize();
  const size_t required_bytes =
      (static_cast<size_t>(height) - 1) * source_stride + min_row_bytes;
  CF_EXPECT_GE(data_size, required_bytes,
               "Frame buffer size " << data_size << " is smaller than required "
                                    << required_bytes);

  return FrameSource{
      .pixels = std::span<const uint8_t>(pixels, data_size),
      .source_stride_pixels =
          static_cast<uint32_t>(source_stride / kRgbaBytesPerPixel),
      .drm_format = rgba_buffer->PixelFormat(),
  };
}

}  // namespace

VulkanVideoEncoder::VulkanVideoEncoder(const VulkanEncoderConfig& config,
                                       const webrtc::SdpVideoFormat& format)
    : config_(config) {
  VLOG(1) << "Creating VulkanVideoEncoder (" << config_.implementation_name
          << ") for format: " << format.ToString();
}

VulkanVideoEncoder::~VulkanVideoEncoder() { ResetSession(); }

void VulkanVideoEncoder::ResetSession() {
  if (session_ != nullptr) {
    session_->StopAndDrain(/*discard_callbacks=*/true);
    session_.reset();
  }
  svc_controller_.reset();
}

int32_t VulkanVideoEncoder::Release() {
  ResetSession();
  return WEBRTC_VIDEO_CODEC_OK;
}

int VulkanVideoEncoder::InitEncode(
    const webrtc::VideoCodec* codec_settings,
    const webrtc::VideoEncoder::Settings& /*settings*/) {
  ResetSession();

  VLOG(1) << "VulkanVideoEncoder::InitEncode (" << config_.implementation_name
          << ")";

  if (codec_settings == nullptr) {
    LOG(ERROR) << "InitEncode: codec_settings is null";
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }
  if (codec_settings->width == 0 || codec_settings->height == 0) {
    LOG(ERROR) << "InitEncode: invalid dimensions " << codec_settings->width
               << "x" << codec_settings->height;
    return WEBRTC_VIDEO_CODEC_ERR_PARAMETER;
  }

  width_ = codec_settings->width;
  height_ = codec_settings->height;
  const uint64_t start_bps =
      static_cast<uint64_t>(codec_settings->startBitrate) * 1000ull;
  bitrate_bps_ = ClampBitrateBps(start_bps, config_.min_bitrate_bps,
                                 config_.max_bitrate_bps);
  framerate_ =
      std::max(1u, static_cast<uint32_t>(codec_settings->maxFramerate));

  const Result<void> result = InitEncodeInner();
  if (!result.has_value()) {
    LOG(ERROR) << "Vulkan encoder initialization failed: " << result.error();
    ResetSession();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  return WEBRTC_VIDEO_CODEC_OK;
}

Result<void> VulkanVideoEncoder::InitEncodeInner() {
  svc_controller_ =
      std::make_unique<webrtc::ScalableVideoControllerNoLayering>();

  VulkanAv1SessionCallbacks callbacks = {
      .on_encoded =
          [this](VulkanAv1EncodedFrame encoded) {
            OnFrameEncoded(std::move(encoded));
          },
      .on_dropped =
          [this](const VulkanAv1FrameMetadata& metadata) {
            OnFrameDropped(metadata);
          },
  };
  session_ = CF_EXPECT(VulkanAv1EncodeSession::Create(
      width_, height_, config_.encode_options, std::move(callbacks)));
  VLOG(1) << "Vulkan AV1 encoder start rates: " << bitrate_bps_ << "bps @"
          << framerate_ << "fps";
  return {};
}

int32_t VulkanVideoEncoder::RegisterEncodeCompleteCallback(
    webrtc::EncodedImageCallback* callback) {
  // Drain any in-flight completion callbacks before swapping the target
  // pointer.
  if (session_ != nullptr) {
    const Result<void> flush = session_->Flush();
    if (!flush.has_value()) {
      LOG(WARNING) << "Flush before callback change failed: " << flush.error();
    }
  }
  callback_ = callback;
  return WEBRTC_VIDEO_CODEC_OK;
}

void VulkanVideoEncoder::SetRates(const RateControlParameters& parameters) {
  if (session_ == nullptr) {
    return;
  }

  int32_t new_bitrate = bitrate_bps_;
  if (parameters.bitrate.get_sum_bps() != 0) {
    new_bitrate =
        ClampBitrateBps(parameters.bitrate.get_sum_bps(),
                        config_.min_bitrate_bps, config_.max_bitrate_bps);
  }

  uint32_t new_framerate = framerate_;
  if (std::isfinite(parameters.framerate_fps) &&
      parameters.framerate_fps > 0.0) {
    const double clamped_fps = std::clamp(parameters.framerate_fps,
                                          kMinFramerateFps, kMaxFramerateFps);
    new_framerate = static_cast<uint32_t>(std::lround(clamped_fps));
  }

  if (new_bitrate == bitrate_bps_ && new_framerate == framerate_) {
    return;
  }
  bitrate_bps_ = new_bitrate;
  framerate_ = new_framerate;
  VLOG(1) << "Vulkan AV1 encoder rates: " << bitrate_bps_ << "bps @"
          << framerate_ << "fps";
}

int32_t VulkanVideoEncoder::Encode(
    const webrtc::VideoFrame& frame,
    const std::vector<webrtc::VideoFrameType>* frame_types) {
  if (session_ == nullptr || callback_ == nullptr) {
    return WEBRTC_VIDEO_CODEC_UNINITIALIZED;
  }

  const Result<void> result = EncodeInner(frame, frame_types);
  if (!result.has_value()) {
    LOG(ERROR) << "Encode failed: " << result.error();
    return WEBRTC_VIDEO_CODEC_ERROR;
  }
  return WEBRTC_VIDEO_CODEC_OK;
}

Result<void> VulkanVideoEncoder::Flush() {
  if (session_ == nullptr) {
    return {};
  }
  return session_->Flush();
}

Result<void> VulkanVideoEncoder::EncodeInner(
    const webrtc::VideoFrame& frame,
    const std::vector<webrtc::VideoFrameType>* frame_types) {
  if (frame_types != nullptr && !frame_types->empty() &&
      (*frame_types)[0] == webrtc::VideoFrameType::kEmptyFrame) {
    return {};
  }

  CF_EXPECT_GT(frame.width(), 0, "Frame width must be positive");
  CF_EXPECT_GT(frame.height(), 0, "Frame height must be positive");
  CF_EXPECT_EQ(static_cast<uint32_t>(frame.width()), width_,
               "Frame width changed since InitEncode");
  CF_EXPECT_EQ(static_cast<uint32_t>(frame.height()), height_,
               "Frame height changed since InitEncode");

  const bool key_frame_requested =
      frame_types != nullptr && !frame_types->empty() &&
      (*frame_types)[0] == webrtc::VideoFrameType::kVideoFrameKey;
  const FrameSource source = CF_EXPECT(ReadFrameSource(frame, width_, height_));

  const VulkanAv1FrameInput input = {
      .pixels = source.pixels,
      .source_stride_pixels = source.source_stride_pixels,
      .drm_format = source.drm_format,
      .key_frame_requested = key_frame_requested,
      .bitrate_bps = bitrate_bps_,
      .framerate = framerate_,
      .metadata =
          {
              .rtp_timestamp = frame.rtp_timestamp(),
              .ntp_time_ms = frame.ntp_time_ms(),
              .capture_time_ms = frame.render_time_ms(),
              .width = width_,
              .height = height_,
              .rotation = static_cast<int>(frame.rotation()),
          },
  };
  return session_->EncodeFrameAsync(input);
}

void VulkanVideoEncoder::OnFrameEncoded(VulkanAv1EncodedFrame encoded) {
  if (callback_ == nullptr) {
    return;
  }

  webrtc::EncodedImage encoded_image;
  encoded_image.SetEncodedData(webrtc::EncodedImageBuffer::Create(
      encoded.bitstream.data(), encoded.bitstream.size()));
  encoded_image._encodedWidth = encoded.metadata.width;
  encoded_image._encodedHeight = encoded.metadata.height;
  encoded_image.SetRtpTimestamp(encoded.metadata.rtp_timestamp);
  encoded_image.ntp_time_ms_ = encoded.metadata.ntp_time_ms;
  encoded_image.capture_time_ms_ = encoded.metadata.capture_time_ms;
  encoded_image.rotation_ =
      static_cast<webrtc::VideoRotation>(encoded.metadata.rotation);
  encoded_image.content_type_ = webrtc::VideoContentType::UNSPECIFIED;
  encoded_image.timing_.flags = webrtc::VideoSendTiming::kInvalid;
  encoded_image._frameType = encoded.key_frame
                                 ? webrtc::VideoFrameType::kVideoFrameKey
                                 : webrtc::VideoFrameType::kVideoFrameDelta;

  webrtc::CodecSpecificInfo codec_specific = {};
  codec_specific.codecType = config_.webrtc_codec_type;
  codec_specific.end_of_picture = true;

  if (svc_controller_ != nullptr) {
    std::vector<webrtc::ScalableVideoController::LayerFrameConfig>
        layer_frames = svc_controller_->NextFrameConfig(encoded.key_frame);
    if (!layer_frames.empty()) {
      if (encoded.key_frame) {
        layer_frames[0].Keyframe();
      }
      codec_specific.generic_frame_info =
          svc_controller_->OnEncodeDone(layer_frames[0]);
      if (encoded.key_frame && codec_specific.generic_frame_info.has_value()) {
        codec_specific.template_structure =
            svc_controller_->DependencyStructure();
        codec_specific.template_structure->resolutions = {
            webrtc::RenderResolution(encoded.metadata.width,
                                     encoded.metadata.height)};
      }
    }
  }

  callback_->OnEncodedImage(encoded_image, &codec_specific);
}

void VulkanVideoEncoder::OnFrameDropped(
    const VulkanAv1FrameMetadata& metadata) {
  if (callback_ == nullptr) {
    return;
  }
  callback_->OnFrameDropped(metadata.rtp_timestamp, /*spatial_id=*/0,
                            /*is_end_of_temporal_unit=*/true);
}

webrtc::VideoEncoder::EncoderInfo VulkanVideoEncoder::GetEncoderInfo() const {
  EncoderInfo info;
  info.supports_native_handle = true;
  info.implementation_name = config_.implementation_name;
  info.has_trusted_rate_controller = true;
  info.is_hardware_accelerated = true;

  info.preferred_pixel_formats = {webrtc::VideoFrameBuffer::Type::kNative};

  info.resolution_bitrate_limits.assign(
      config_.bitrate_limits,
      config_.bitrate_limits + config_.bitrate_limits_count);

  return info;
}

}  // namespace cuttlefish
