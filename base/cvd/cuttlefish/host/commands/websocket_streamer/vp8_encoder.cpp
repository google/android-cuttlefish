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

#include "cuttlefish/host/commands/websocket_streamer/vp8_encoder.h"

#include <stddef.h>
#include <stdint.h>

#include <functional>
#include <string_view>

#include "drm/drm_fourcc.h"
#include "libyuv/convert.h"
#include "vpx/vp8cx.h"
#include "vpx/vpx_encoder.h"
#include "vpx/vpx_image.h"

#include "cuttlefish/host/commands/websocket_streamer/frame.h"
#include "cuttlefish/host/commands/websocket_streamer/protocol.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish::websocket_streamer {

Vp8Encoder::~Vp8Encoder() { Destroy(); }

Result<void> Vp8Encoder::Encode(
    const Frame& frame, uint32_t bitrate_kbps, bool force_keyframe,
    const std::function<void(PacketType, std::string_view)>& on_packet) {
  // libyuv and libvpx take the sizes as int
  const int width = static_cast<int>(frame.info.width);
  const int height = static_cast<int>(frame.info.height);
  const int stride = static_cast<int>(frame.info.stride_bytes);
  CF_EXPECTF(width > 0 && height > 0 && width <= 16383 && height <= 16383,
             "Invalid frame dimensions: {}x{}", width, height);
  CF_EXPECTF(frame.info.fourcc_format == DRM_FORMAT_ARGB8888 ||
                 frame.info.fourcc_format == DRM_FORMAT_XRGB8888 ||
                 frame.info.fourcc_format == DRM_FORMAT_ABGR8888 ||
                 frame.info.fourcc_format == DRM_FORMAT_XBGR8888,
             "Unsupported fourcc format: {}", frame.info.fourcc_format);
  CF_EXPECTF(stride >= width * 4, "Stride {} is too small for width {}", stride,
             width);
  if (!initialized_ || config_.g_w != frame.info.width ||
      config_.g_h != frame.info.height) {
    CF_EXPECTF(Init(width, height, bitrate_kbps),
               "Failed to set up the VP8 encoder for {}x{}", width, height);
  } else if (config_.rc_target_bitrate != bitrate_kbps) {
    config_.rc_target_bitrate = bitrate_kbps;
    const vpx_codec_err_t config_error =
        vpx_codec_enc_config_set(&context_, &config_);
    CF_EXPECTF(config_error == VPX_CODEC_OK,
               "Failed to set the VP8 target bitrate to {} kbps: {}",
               bitrate_kbps, vpx_codec_err_to_string(config_error));
  }

  const size_t y_size = static_cast<size_t>(width) * height;
  const int uv_width = (width + 1) / 2;
  const int uv_height = (height + 1) / 2;
  const size_t uv_size = static_cast<size_t>(uv_width) * uv_height;
  yuv_buffer_.resize(y_size + 2 * uv_size);
  uint8_t* y_plane = yuv_buffer_.data();
  uint8_t* u_plane = y_plane + y_size;
  uint8_t* v_plane = u_plane + uv_size;
  if (frame.info.fourcc_format == DRM_FORMAT_ARGB8888 ||
      frame.info.fourcc_format == DRM_FORMAT_XRGB8888) {
    libyuv::ARGBToI420(frame.pixels.data(), stride, y_plane, width, u_plane,
                       uv_width, v_plane, uv_width, width, height);
  } else {
    libyuv::ABGRToI420(frame.pixels.data(), stride, y_plane, width, u_plane,
                       uv_width, v_plane, uv_width, width, height);
  }

  vpx_image_t image = {};
  image.fmt = VPX_IMG_FMT_I420;
  image.w = image.d_w = width;
  image.h = image.d_h = height;
  image.bps = 12;
  image.planes[VPX_PLANE_Y] = y_plane;
  image.stride[VPX_PLANE_Y] = width;
  image.planes[VPX_PLANE_U] = u_plane;
  image.stride[VPX_PLANE_U] = uv_width;
  image.planes[VPX_PLANE_V] = v_plane;
  image.stride[VPX_PLANE_V] = uv_width;

  const vpx_enc_frame_flags_t flags = force_keyframe ? VPX_EFLAG_FORCE_KF : 0;
  CF_EXPECTF(vpx_codec_encode(&context_, &image, ++frame_count_, 1, flags,
                              VPX_DL_REALTIME) == VPX_CODEC_OK,
             "Failed to encode a frame: {}", vpx_codec_error(&context_));
  vpx_codec_iter_t iter = nullptr;
  while (const vpx_codec_cx_pkt_t* packet =
             vpx_codec_get_cx_data(&context_, &iter)) {
    if (packet->kind != VPX_CODEC_CX_FRAME_PKT) {
      continue;
    }
    const PacketType type = (packet->data.frame.flags & VPX_FRAME_IS_KEY)
                                ? PacketType::kVp8Keyframe
                                : PacketType::kVp8Delta;
    on_packet(type,
              std::string_view(static_cast<const char*>(packet->data.frame.buf),
                               packet->data.frame.sz));
  }
  return {};
}

Result<void> Vp8Encoder::Init(int width, int height, uint32_t bitrate_kbps) {
  Destroy();
  const vpx_codec_err_t config_error =
      vpx_codec_enc_config_default(vpx_codec_vp8_cx(), &config_, 0);
  CF_EXPECTF(config_error == VPX_CODEC_OK,
             "Failed to get the default VP8 config: {}",
             vpx_codec_err_to_string(config_error));
  config_.g_w = width;
  config_.g_h = height;
  config_.g_timebase = {1, 60};
  config_.g_threads = 2;
  config_.g_error_resilient = VPX_ERROR_RESILIENT_DEFAULT;
  config_.g_lag_in_frames = 0;
  config_.rc_end_usage = VPX_CBR;
  config_.rc_target_bitrate = bitrate_kbps;
  config_.rc_min_quantizer = 2;
  config_.rc_max_quantizer = 56;
  config_.rc_buf_initial_sz = 500;
  config_.rc_buf_optimal_sz = 600;
  config_.rc_buf_sz = 1000;
  config_.rc_undershoot_pct = 95;
  config_.rc_overshoot_pct = 25;
  config_.kf_mode = VPX_KF_AUTO;
  config_.kf_min_dist = 0;
  config_.kf_max_dist = 60;
  const vpx_codec_err_t init_error =
      vpx_codec_enc_init(&context_, vpx_codec_vp8_cx(), &config_, 0);
  CF_EXPECTF(init_error == VPX_CODEC_OK,
             "Failed to initialize the VP8 encoder: {}",
             vpx_codec_err_to_string(init_error));
  vpx_codec_control(&context_, VP8E_SET_CPUUSED, 6);
  vpx_codec_control(&context_, VP8E_SET_NOISE_SENSITIVITY, 0);
  vpx_codec_control(&context_, VP8E_SET_STATIC_THRESHOLD, 1);
  vpx_codec_control(&context_, VP8E_SET_TOKEN_PARTITIONS,
                    VP8_ONE_TOKENPARTITION);
  initialized_ = true;
  frame_count_ = 0;
  return {};
}

void Vp8Encoder::Destroy() {
  if (initialized_) {
    vpx_codec_destroy(&context_);
    initialized_ = false;
  }
}

}  // namespace cuttlefish::websocket_streamer
