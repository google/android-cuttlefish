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
#include <memory>
#include <span>
#include <vector>

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Returns true if this host can encode AV1 through Vulkan Video.
// Thread-safe; probes lazily on first call and caches the result.
bool IsVulkanAv1EncodeSupported();

// Caller-supplied metadata carried transparently through the async encode
// pipeline and returned to the completion or drop callback.
struct VulkanAv1FrameMetadata {
  uint32_t rtp_timestamp = 0;
  int64_t ntp_time_ms = 0;
  int64_t capture_time_ms = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  int rotation = 0;
};

// One RGBA frame submitted for encoding along with its dynamic rate control
// target and opaque caller metadata.
struct VulkanAv1FrameInput {
  std::span<const uint8_t> pixels;
  // Distance between source rows, in pixels.
  uint32_t source_stride_pixels = 0;
  // DRM fourcc pixel format (`DRM_FORMAT_ABGR8888`, `DRM_FORMAT_XBGR8888`,
  // `DRM_FORMAT_ARGB8888`, or `DRM_FORMAT_XRGB8888`).
  uint32_t drm_format = 0;
  bool key_frame_requested = false;
  int32_t bitrate_bps = 0;
  uint32_t framerate = 30;
  VulkanAv1FrameMetadata metadata;
};

// One encoded frame, with the sequence header in front of a key frame.
struct VulkanAv1EncodedFrame {
  std::vector<uint8_t> bitstream;
  bool key_frame = false;
  VulkanAv1FrameMetadata metadata;
};

// Callbacks invoked from the session's completion worker thread in submission
// order.
struct VulkanAv1SessionCallbacks {
  std::function<void(VulkanAv1EncodedFrame)> on_encoded;
  std::function<void(const VulkanAv1FrameMetadata&)> on_dropped;
};

// Hardware AV1 encoder built on VK_KHR_video_encode_av1.
//
// Takes packed 4-byte RGBA/BGRA frames and converts them to NV12 using a
// compute shader when supported by the device (or libyuv on the host
// otherwise). Uses a rotating ring of per-frame GPU resources and a dedicated
// completion worker thread so submission overlaps with GPU encoding and
// bitstream readback. Submission methods (`EncodeFrameAsync`, `Flush`,
// `StopAndDrain`) are called from one producer thread.
class VulkanAv1EncodeSession {
 public:
  static Result<std::unique_ptr<VulkanAv1EncodeSession>> Create(
      uint32_t width, uint32_t height,
      const VulkanAv1EncodeOptions& options = {},
      VulkanAv1SessionCallbacks callbacks = {});

  ~VulkanAv1EncodeSession();

  VulkanAv1EncodeSession(const VulkanAv1EncodeSession&) = delete;
  VulkanAv1EncodeSession& operator=(const VulkanAv1EncodeSession&) = delete;

  // Pipelined async encode: acquires a free frame slot, uploads NV12, submits
  // transfer + encode to the GPU, hands the slot to the completion worker, and
  // returns without waiting for GPU encode completion.
  Result<void> EncodeFrameAsync(const VulkanAv1FrameInput& frame);

  // Blocks until all submitted async frames have completed and their callbacks
  // have returned.
  Result<void> Flush();

  // Stops the completion worker, drains all in-flight GPU work, and joins the
  // worker thread. When `discard_callbacks` is true, suppresses pending
  // callbacks so callers can safely tear down callback targets.
  void StopAndDrain(bool discard_callbacks);

 private:
  struct Impl;
  explicit VulkanAv1EncodeSession(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}  // namespace cuttlefish
