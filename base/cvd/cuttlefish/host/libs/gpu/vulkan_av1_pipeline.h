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

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_syntax.h"
#include "cuttlefish/host/libs/gpu/vulkan_frame_sync.h"
#include "cuttlefish/host/libs/gpu/vulkan_nv12_image_loader.h"
#include "cuttlefish/host/libs/gpu/vulkan_resources.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Default predictive frame count reported when the driver requires
// gopRemainingPredictive and the stream has an unbounded GOP.
constexpr uint32_t kDefaultGopRemainingPredictive = 60;

// Per-frame encoding plan shared across recording, GPU submission, and
// completion worker logging/delivery.
struct Av1FramePlan {
  FrameSerial serial;
  bool key_frame = false;
  uint8_t order_hint = 0;
  uint32_t gop_remaining_predictive = kDefaultGopRemainingPredictive;
  VulkanRateControlState active_rate;
  VulkanRateControlState target_rate;
};

// Per-frame GPU and CPU scratch resources for one rotating slot in the async
// encode ring. Owned exclusively by either the producer thread (during
// upload/record/submit) or the completion worker thread (during wait/readback).
struct VulkanAv1FrameSlot {
  VkObjectPath path;
  VulkanImage input;
  VulkanNv12ImageLoader input_loader;
  MappedVulkanBuffer output;
  vk::raii::QueryPool query_pool{nullptr};
  VulkanCommandSlot transfer_cmd;
  VulkanCommandSlot encode_cmd;
  FrameSyncTracker sync;
};

// Owns all Vulkan Video AV1 session objects, settled config, DPB state,
// per-frame slots, and a reference to its parent VulkanVideoDevice, and
// records/submits the init, staging-copy, and encode command buffers for one
// session.
class VulkanAv1Pipeline {
 public:
  static Result<VulkanAv1Pipeline> Create(
      std::shared_ptr<VulkanVideoDevice> device,
      const VulkanAv1EncodeConfig& config);

  VulkanAv1Pipeline(const VulkanAv1Pipeline&) = delete;
  VulkanAv1Pipeline& operator=(const VulkanAv1Pipeline&) = delete;
  VulkanAv1Pipeline(VulkanAv1Pipeline&&) noexcept = default;
  VulkanAv1Pipeline& operator=(VulkanAv1Pipeline&&) = delete;

  std::string_view name() const { return path_.str(); }
  const VulkanAv1EncodeConfig& config() const { return config_; }
  const std::vector<uint8_t>& sequence_header() const {
    return sequence_header_;
  }
  size_t slot_count() const { return frame_slots_.size(); }
  VulkanAv1FrameSlot& slot(size_t index) { return frame_slots_[index]; }
  const VulkanAv1FrameSlot& slot(size_t index) const {
    return frame_slots_[index];
  }
  FrameSyncTracker& control_sync() { return control_sync_; }

  bool HasReferenceFrame() const { return dpb_.ReferenceSlot().has_value(); }
  void CommitDpb(bool key_frame, uint8_t order_hint) {
    dpb_.Commit(key_frame, order_hint);
  }
  void ResetDpb() {
    dpb_ = Av1DpbPingPong(config_.dpb_slots, config_.anchor_dpb_on_keyframe);
  }

  // Records a dedicated control-only coding scope that transitions the DPB to
  // VIDEO_ENCODE_DPB_KHR, resets the video session, and applies quality level
  // and initial rate control before frame 0 (or after a mid-stream reset).
  Result<void> RecordInit(VulkanRateControlState initial_rate,
                          ControlSerial control_serial);

  // Submits the recorded init/reset control command buffer on the encode queue.
  Result<void> SubmitInit(ControlSerial control_serial);

  // Records both the staging copy (compute queue) and encode (encode queue)
  // command buffers for `plan` on `slot_index`.
  Result<void> RecordFrame(size_t slot_index, const Av1FramePlan& plan);

  // Submits both recorded stages for `slot_index`, chaining the encode wait
  // onto the same stage constant used by RecordFrame's input image barrier.
  Result<void> SubmitFrame(size_t slot_index, const Av1FramePlan& plan);

 private:
  VulkanAv1Pipeline(std::shared_ptr<VulkanVideoDevice> device,
                    VkObjectPath path, VulkanAv1EncodeConfig config,
                    std::vector<vk::raii::DeviceMemory> video_session_memory,
                    vk::raii::VideoSessionKHR video_session,
                    vk::raii::VideoSessionParametersKHR session_parameters,
                    std::vector<uint8_t> sequence_header, VulkanImage dpb_image,
                    VulkanCommandSlot control_cmd,
                    FrameSyncTracker control_sync, Av1DpbPingPong dpb,
                    std::vector<VulkanAv1FrameSlot> frame_slots);

  Result<void> RecordInputLoad(size_t slot_index, FrameSerial frame_serial);
  Result<void> RecordEncode(size_t slot_index, const Av1FramePlan& plan);

  // Strictly top-down declaration order (destroyed bottom-to-top):
  // frame_slots_ -> control_sync_ -> control_cmd_ -> dpb_image_ ->
  // session_parameters_ -> video_session_ -> video_session_memory_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  VkObjectPath path_;
  VulkanAv1EncodeConfig config_;
  std::vector<vk::raii::DeviceMemory> video_session_memory_;
  vk::raii::VideoSessionKHR video_session_{nullptr};
  vk::raii::VideoSessionParametersKHR session_parameters_{nullptr};
  std::vector<uint8_t> sequence_header_;
  VulkanImage dpb_image_;
  VulkanCommandSlot control_cmd_;
  FrameSyncTracker control_sync_;
  Av1DpbPingPong dpb_;
  std::vector<VulkanAv1FrameSlot> frame_slots_;
};

}  // namespace cuttlefish
