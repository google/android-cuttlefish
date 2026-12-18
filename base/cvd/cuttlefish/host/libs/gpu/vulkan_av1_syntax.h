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

#include <array>
#include <optional>

#include "vk_video/vulkan_video_codec_av1std.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"

namespace cuttlefish {

// Width of the frame order hint the sequence header declares.
constexpr uint32_t kAv1OrderHintBits = 8;

// Two-slot DPB bookkeeping for low-delay P frames. By default, inter frames
// ping-pong between slots so each frame references the previous reconstructed
// picture and writes its own into the other slot. When `anchor_on_keyframe` is
// enabled (NVIDIA Blackwell workaround), a key frame anchors slot 0 as the
// active reference while inter frames predict from slot 0 and write their setup
// reconstruction into slot 1 (keeping `pSetupReferenceSlot` non-null per
// VUID-vkCmdEncodeVideoKHR-pEncodeInfo-08377 without ever reading back the
// swizzled inter surface). AV1's eight reference buffers are addressed by the
// same index as the DPB slot, so a frame refreshing slot n also refreshes
// buffer n.
class Av1DpbPingPong {
 public:
  explicit Av1DpbPingPong(uint32_t slot_count, bool anchor_on_keyframe = false);

  // The slot the next frame reconstructs into.
  int32_t SetupSlot(bool key_frame) const;
  // The slot an inter frame references, if there is one yet.
  std::optional<int32_t> ReferenceSlot() const { return reference_slot_; }
  uint8_t ReferenceOrderHint() const { return reference_order_hint_; }
  StdVideoAV1FrameType ReferenceFrameType() const {
    return reference_frame_type_;
  }
  // The order hints a decoder holds for AV1's eight reference buffers. Every
  // inter frame carries them while error resilient mode is on.
  const std::array<uint8_t, STD_VIDEO_AV1_NUM_REF_FRAMES>& RefOrderHints()
      const {
    return ref_order_hints_;
  }

  // Records a frame the device accepted.
  void Commit(bool key_frame, uint8_t order_hint);

 private:
  uint32_t slot_count_;
  bool anchor_on_keyframe_ = false;
  std::optional<int32_t> reference_slot_;
  uint8_t reference_order_hint_ = 0;
  StdVideoAV1FrameType reference_frame_type_ = STD_VIDEO_AV1_FRAME_TYPE_KEY;
  std::array<uint8_t, STD_VIDEO_AV1_NUM_REF_FRAMES> ref_order_hints_ = {};
};

// Dynamic bitrate and framerate applied to a coding scope or rate-control
// update command.
struct VulkanRateControlState {
  int32_t bitrate_bps = 0;
  uint32_t framerate = 30;

  bool operator==(const VulkanRateControlState&) const = default;
};

// The rate control structures the driver reads, kept together because they
// point at each other and have to outlive the command that consumes them.
class VulkanRateControlChain {
 public:
  VulkanRateControlChain(const VulkanAv1EncodeConfig& config,
                         VulkanRateControlState rate);

  VulkanRateControlChain(const VulkanRateControlChain&) = delete;
  VulkanRateControlChain& operator=(const VulkanRateControlChain&) = delete;

  const VkVideoEncodeRateControlInfoKHR& info() const { return info_; }

 private:
  VkVideoEncodeAV1RateControlLayerInfoKHR av1_layer_;
  VkVideoEncodeRateControlLayerInfoKHR layer_;
  VkVideoEncodeAV1RateControlInfoKHR av1_info_;
  VkVideoEncodeRateControlInfoKHR info_;
};

// The AV1 sequence header and operating point the session parameters are
// created from. The structures point at each other, so this is neither copied
// nor moved.
class Av1SequenceHeaderInfo {
 public:
  explicit Av1SequenceHeaderInfo(const VulkanAv1EncodeConfig& config);

  Av1SequenceHeaderInfo(const Av1SequenceHeaderInfo&) = delete;
  Av1SequenceHeaderInfo& operator=(const Av1SequenceHeaderInfo&) = delete;

  const StdVideoAV1SequenceHeader& sequence_header() const {
    return sequence_header_;
  }
  const StdVideoEncodeAV1OperatingPointInfo& operating_point() const {
    return operating_point_;
  }

 private:
  StdVideoAV1ColorConfig color_config_;
  StdVideoAV1SequenceHeader sequence_header_;
  StdVideoEncodeAV1OperatingPointInfo operating_point_;
};

// The AV1 picture information an encode command carries, with the reference
// information of its setup and reference slots. The structures point at each
// other, so this is neither copied nor moved.
class Av1PictureInfo {
 public:
  Av1PictureInfo(const VulkanAv1EncodeConfig& config, const Av1DpbPingPong& dpb,
                 bool key_frame, uint8_t order_hint);

  Av1PictureInfo(const Av1PictureInfo&) = delete;
  Av1PictureInfo& operator=(const Av1PictureInfo&) = delete;

  const VkVideoEncodeAV1PictureInfoKHR& info() const {
    return av1_picture_info_;
  }
  const VkVideoEncodeAV1DpbSlotInfoKHR& setup_slot_info() const {
    return setup_dpb_slot_info_;
  }
  const VkVideoEncodeAV1DpbSlotInfoKHR& reference_slot_info() const {
    return reference_dpb_slot_info_;
  }

 private:
  std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_COLS> mi_col_starts_{};
  std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_ROWS> mi_row_starts_{};
  std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_COLS> width_in_sbs_minus_1_{};
  std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_ROWS> height_in_sbs_minus_1_{};
  StdVideoAV1TileInfo tile_info_;
  StdVideoAV1Quantization quantization_;
  StdVideoAV1LoopFilter loop_filter_;
  StdVideoAV1CDEF cdef_;
  StdVideoEncodeAV1PictureInfo picture_info_;
  VkVideoEncodeAV1PictureInfoKHR av1_picture_info_;
  StdVideoEncodeAV1ReferenceInfo setup_reference_info_;
  VkVideoEncodeAV1DpbSlotInfoKHR setup_dpb_slot_info_;
  StdVideoEncodeAV1ReferenceInfo reference_info_;
  VkVideoEncodeAV1DpbSlotInfoKHR reference_dpb_slot_info_;
};

}  // namespace cuttlefish
