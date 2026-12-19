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

#include "cuttlefish/host/libs/gpu/vulkan_av1_syntax.h"

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <array>
#include <bit>
#include <optional>

#include "vk_video/vulkan_video_codec_av1std.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"

namespace cuttlefish {
namespace {

// Peak allowance over the target for the variable bitrate mode, in percent.
// The constant bitrate mode is required to have none.
constexpr uint64_t kVbrPeakPercent = 150;

constexpr uint8_t kRefreshAllFrames = (1u << STD_VIDEO_AV1_NUM_REF_FRAMES) - 1;

VkVideoEncodeAV1RateControlLayerInfoKHR QIndexLayerInfo(
    const VulkanAv1EncodeConfig& config) {
  return VkVideoEncodeAV1RateControlLayerInfoKHR{
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_RATE_CONTROL_LAYER_INFO_KHR,
      .pNext = nullptr,
      .useMinQIndex = VK_TRUE,
      .minQIndex = {config.min_q_index, config.min_q_index, config.min_q_index},
      .useMaxQIndex = VK_TRUE,
      .maxQIndex = {config.max_q_index, config.max_q_index, config.max_q_index},
      .useMaxFrameSize = VK_FALSE,
      .maxFrameSize = {0, 0, 0},
  };
}

VkVideoEncodeAV1RateControlInfoKHR Av1RateControlInfo() {
  return VkVideoEncodeAV1RateControlInfoKHR{
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_RATE_CONTROL_INFO_KHR,
      .pNext = nullptr,
      .flags = 0,
      .gopFrameCount = 0,
      .keyFramePeriod = 0,
      .consecutiveBipredictiveFrameCount = 0,
      .temporalLayerCount = 1,
  };
}

uint8_t BitsMinusOne(uint32_t max_value) {
  return max_value == 0 ? 0
                        : static_cast<uint8_t>(std::bit_width(max_value) - 1);
}

// BT.709 limited range, fixed here so the color conversion and the signalled
// bitstream agree.
StdVideoAV1ColorConfig Bt709ColorConfig() {
  return StdVideoAV1ColorConfig{
      .flags =
          {
              .mono_chrome = 0,
              .color_range = 0,
              .separate_uv_delta_q = 0,
              .color_description_present_flag = 1,
          },
      .BitDepth = 8,
      .subsampling_x = 1,
      .subsampling_y = 1,
      .reserved1 = 0,
      .color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_BT_709,
      .transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_BT_709,
      .matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_BT_709,
      .chroma_sample_position = STD_VIDEO_AV1_CHROMA_SAMPLE_POSITION_UNKNOWN,
  };
}

StdVideoAV1SequenceHeaderFlags SequenceHeaderFlags(
    bool use_128x128_superblock) {
  return StdVideoAV1SequenceHeaderFlags{
      .still_picture = 0,
      .reduced_still_picture_header = 0,
      .use_128x128_superblock = use_128x128_superblock ? 1u : 0u,
      // Some encoders use neither intra tool and a driver may still return
      // these flags as requested, which leaves decoders expecting syntax the
      // frames do not carry.
      .enable_filter_intra = 0,
      .enable_intra_edge_filter = 0,
      .enable_interintra_compound = 0,
      .enable_masked_compound = 0,
      .enable_warped_motion = 0,
      .enable_dual_filter = 0,
      .enable_order_hint = 1,
      .enable_jnt_comp = 0,
      .enable_ref_frame_mvs = 0,
      .frame_id_numbers_present_flag = 0,
      .enable_superres = 0,
      .enable_cdef = 1,
      .enable_restoration = 0,
      .film_grain_params_present = 0,
      .timing_info_present_flag = 0,
      .initial_display_delay_present_flag = 0,
  };
}

StdVideoAV1SequenceHeader SequenceHeader(
    const VulkanAv1EncodeConfig& config,
    const StdVideoAV1ColorConfig* color_config) {
  const uint32_t width_minus_1 =
      config.coded_extent.width > 0 ? config.coded_extent.width - 1 : 0;
  const uint32_t height_minus_1 =
      config.coded_extent.height > 0 ? config.coded_extent.height - 1 : 0;
  return StdVideoAV1SequenceHeader{
      .flags = SequenceHeaderFlags(config.use_128x128_superblock),
      .seq_profile = STD_VIDEO_AV1_PROFILE_MAIN,
      .frame_width_bits_minus_1 = BitsMinusOne(width_minus_1),
      .frame_height_bits_minus_1 = BitsMinusOne(height_minus_1),
      .max_frame_width_minus_1 = static_cast<uint16_t>(width_minus_1),
      .max_frame_height_minus_1 = static_cast<uint16_t>(height_minus_1),
      .delta_frame_id_length_minus_2 = 0,
      .additional_frame_id_length_minus_1 = 0,
      .order_hint_bits_minus_1 = kAv1OrderHintBits - 1,
      .seq_force_integer_mv = STD_VIDEO_AV1_SELECT_INTEGER_MV,
      .seq_force_screen_content_tools =
          STD_VIDEO_AV1_SELECT_SCREEN_CONTENT_TOOLS,
      .reserved1 = {},
      .pColorConfig = color_config,
      // timing_info_present_flag is 0, so omit pTimingInfo.
      .pTimingInfo = nullptr,
  };
}

StdVideoEncodeAV1OperatingPointInfo OperatingPoint(StdVideoAV1Level level) {
  return StdVideoEncodeAV1OperatingPointInfo{
      .flags =
          {
              .decoder_model_present_for_this_op = 0,
              .low_delay_mode_flag = 1,
              .initial_display_delay_present_for_this_op = 0,
          },
      .operating_point_idc = 0,
      .seq_level_idx = static_cast<uint8_t>(level),
      .seq_tier = 0,
      .decoder_buffer_delay = 0,
      .encoder_buffer_delay = 0,
      .initial_display_delay_minus_1 = 0,
  };
}

// Populates uniform tile partitions per AV1 §5.9.15 and returns actual tile
// count written along one axis.
template <size_t N>
uint8_t FillUniformTiles(uint32_t total_sbs, uint32_t requested_tiles,
                         uint32_t sb_size_in_mi,
                         std::array<uint16_t, N>& mi_starts,
                         std::array<uint16_t, N>& size_in_sbs_minus_1) {
  const uint32_t clamped_sbs = std::max<uint32_t>(1u, total_sbs);
  const uint32_t clamped_tiles = std::clamp<uint32_t>(
      requested_tiles, 1u, std::min<uint32_t>(clamped_sbs, N));
  const uint32_t tile_step = (clamped_sbs + clamped_tiles - 1) / clamped_tiles;

  uint32_t count = 0;
  for (uint32_t start_sb = 0; start_sb < clamped_sbs && count < N;
       start_sb += tile_step) {
    const uint32_t span = std::min(tile_step, clamped_sbs - start_sb);
    mi_starts[count] = static_cast<uint16_t>(start_sb * sb_size_in_mi);
    size_in_sbs_minus_1[count] = static_cast<uint16_t>(span - 1);
    count++;
  }
  return static_cast<uint8_t>(count);
}

StdVideoAV1TileInfo BuildTileInfo(
    const VulkanAv1EncodeConfig& config,
    std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_COLS>& mi_col_starts,
    std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_ROWS>& mi_row_starts,
    std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_COLS>& width_in_sbs_minus_1,
    std::array<uint16_t, STD_VIDEO_AV1_MAX_TILE_ROWS>& height_in_sbs_minus_1) {
  const uint32_t sb_size = config.use_128x128_superblock ? 128u : 64u;
  // One AV1 mode info (MI) unit is 4x4 pixels.
  const uint32_t sb_size_in_mi = sb_size / 4u;
  const uint32_t sb_cols = std::max<uint32_t>(
      1u, (config.coded_extent.width + sb_size - 1) / sb_size);
  const uint32_t sb_rows = std::max<uint32_t>(
      1u, (config.coded_extent.height + sb_size - 1) / sb_size);

  const uint8_t tile_cols =
      FillUniformTiles(sb_cols, config.tile_cols, sb_size_in_mi, mi_col_starts,
                       width_in_sbs_minus_1);
  const uint8_t tile_rows =
      FillUniformTiles(sb_rows, config.tile_rows, sb_size_in_mi, mi_row_starts,
                       height_in_sbs_minus_1);

  return StdVideoAV1TileInfo{
      .flags = {.uniform_tile_spacing_flag = 1},
      .TileCols = tile_cols,
      .TileRows = tile_rows,
      .context_update_tile_id = 0,
      .tile_size_bytes_minus_1 = 0,
      .reserved1 = {},
      .pMiColStarts = mi_col_starts.data(),
      .pMiRowStarts = mi_row_starts.data(),
      .pWidthInSbsMinus1 = width_in_sbs_minus_1.data(),
      .pHeightInSbsMinus1 = height_in_sbs_minus_1.data(),
  };
}

StdVideoAV1Quantization Quantization(uint32_t q_index) {
  return StdVideoAV1Quantization{
      .flags = {.using_qmatrix = 0, .diff_uv_delta = 0},
      .base_q_idx = static_cast<uint8_t>(std::min<uint32_t>(q_index, 255u)),
      .DeltaQYDc = 0,
      .DeltaQUDc = 0,
      .DeltaQUAc = 0,
      .DeltaQVDc = 0,
      .DeltaQVAc = 0,
      .qm_y = 0,
      .qm_u = 0,
      .qm_v = 0,
  };
}

StdVideoEncodeAV1PictureInfoFlags PictureFlags(
    const VulkanAv1EncodeConfig& config, bool key_frame) {
  const bool padded = config.coded_extent.width != config.width ||
                      config.coded_extent.height != config.height;
  return StdVideoEncodeAV1PictureInfoFlags{
      .error_resilient_mode = 1,
      .disable_cdf_update = 0,
      .use_superres = 0,
      .render_and_frame_size_different = padded ? 1u : 0u,
      .allow_screen_content_tools = 0,
      .is_filter_switchable = 0,
      .force_integer_mv = 0,
      .frame_size_override_flag = 0,
      .buffer_removal_time_present_flag = 0,
      .allow_intrabc = 0,
      .frame_refs_short_signaling = 0,
      .allow_high_precision_mv = 0,
      .is_motion_mode_switchable = 0,
      .use_ref_frame_mvs = 0,
      .disable_frame_end_update_cdf = 0,
      .allow_warped_motion = 0,
      .reduced_tx_set = 0,
      .skip_mode_present = 0,
      .delta_q_present = 0,
      .delta_lf_present = 0,
      .delta_lf_multi = 0,
      .segmentation_enabled = 0,
      .segmentation_update_map = 0,
      .segmentation_temporal_update = 0,
      .segmentation_update_data = 0,
      .UsesLr = 0,
      .usesChromaLr = 0,
      .show_frame = 1,
      .showable_frame = key_frame ? 0u : 1u,
  };
}

StdVideoEncodeAV1PictureInfo StdPictureInfo(
    const VulkanAv1EncodeConfig& config, const Av1DpbPingPong& dpb,
    bool key_frame, uint8_t order_hint, const StdVideoAV1TileInfo* tile_info,
    const StdVideoAV1Quantization* quantization,
    const StdVideoAV1LoopFilter* loop_filter, const StdVideoAV1CDEF* cdef) {
  const bool padded = config.coded_extent.width != config.width ||
                      config.coded_extent.height != config.height;
  // In AV1 (§6.8.4–6.8.5), RenderWidth/RenderHeight is always a display scaling
  // hint rather than a crop, so only set render_width_minus_1 /
  // render_height_minus_1 when alignment > 8 forced coded_extent above the
  // visible dimensions.
  const uint16_t render_width_minus_1 =
      padded && config.width > 0 ? static_cast<uint16_t>(config.width - 1) : 0;
  const uint16_t render_height_minus_1 =
      padded && config.height > 0 ? static_cast<uint16_t>(config.height - 1)
                                  : 0;
  const int32_t setup_slot = dpb.SetupSlot(key_frame);
  const std::optional<int32_t> reference_slot =
      key_frame ? std::nullopt : dpb.ReferenceSlot();

  // A key frame refreshes every reference buffer; an inter frame refreshes the
  // one buffer that shares its index with the slot it reconstructs into.
  const uint8_t refresh_frame_flags =
      key_frame ? kRefreshAllFrames : static_cast<uint8_t>(1u << setup_slot);

  StdVideoEncodeAV1PictureInfo picture_info = {
      .flags = PictureFlags(config, key_frame),
      .frame_type = key_frame ? STD_VIDEO_AV1_FRAME_TYPE_KEY
                              : STD_VIDEO_AV1_FRAME_TYPE_INTER,
      .frame_presentation_time = 0,
      .current_frame_id = 0,
      .order_hint = order_hint,
      // Error resilient mode leaves no primary reference, so every frame
      // starts from the default probabilities.
      .primary_ref_frame = STD_VIDEO_AV1_PRIMARY_REF_NONE,
      .refresh_frame_flags = refresh_frame_flags,
      .coded_denom = 0,
      .render_width_minus_1 = render_width_minus_1,
      .render_height_minus_1 = render_height_minus_1,
      .interpolation_filter = STD_VIDEO_AV1_INTERPOLATION_FILTER_EIGHTTAP,
      .TxMode = STD_VIDEO_AV1_TX_MODE_SELECT,
      .delta_q_res = 0,
      .delta_lf_res = 0,
      .ref_order_hint = {},
      .ref_frame_idx = {-1, -1, -1, -1, -1, -1, -1},
      .reserved1 = {},
      .delta_frame_id_minus_1 = {},
      .pTileInfo = tile_info,
      .pQuantization = quantization,
      .pSegmentation = nullptr,
      .pLoopFilter = loop_filter,
      .pCDEF = cdef,
      .pLoopRestoration = nullptr,
      .pGlobalMotion = nullptr,
      .pExtensionHeader = nullptr,
      .pBufferRemovalTimes = nullptr,
  };
  if (reference_slot.has_value()) {
    std::ranges::copy(dpb.RefOrderHints(), picture_info.ref_order_hint);
    // Every reference name resolves to the one buffer this frame predicts
    // from, which is the only one the driver is allowed to use.
    std::ranges::fill(picture_info.ref_frame_idx,
                      static_cast<int8_t>(*reference_slot));
  }
  return picture_info;
}

VkVideoEncodeAV1PictureInfoKHR EncodePictureInfo(
    const VulkanAv1EncodeConfig& config, const Av1DpbPingPong& dpb,
    bool key_frame, const StdVideoEncodeAV1PictureInfo* std_picture_info) {
  // The quantizer index is the encoder's to pick only where rate control is
  // switched off; otherwise it has to be zero.
  const uint32_t constant_q_index =
      config.rate_control_mode ==
              VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR
          ? config.q_index
          : 0;
  const std::optional<int32_t> reference_slot =
      key_frame ? std::nullopt : dpb.ReferenceSlot();

  VkVideoEncodeAV1PictureInfoKHR picture_info = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PICTURE_INFO_KHR,
      .pNext = nullptr,
      .predictionMode =
          key_frame ? VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_INTRA_ONLY_KHR
                    : VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_SINGLE_REFERENCE_KHR,
      .rateControlGroup =
          key_frame ? VK_VIDEO_ENCODE_AV1_RATE_CONTROL_GROUP_INTRA_KHR
                    : VK_VIDEO_ENCODE_AV1_RATE_CONTROL_GROUP_PREDICTIVE_KHR,
      .constantQIndex = constant_q_index,
      .pStdPictureInfo = std_picture_info,
      .referenceNameSlotIndices = {-1, -1, -1, -1, -1, -1, -1},
      .primaryReferenceCdfOnly = VK_FALSE,
      .generateObuExtensionHeader = VK_FALSE,
  };
  if (reference_slot.has_value()) {
    picture_info.referenceNameSlotIndices[0] = *reference_slot;
  }
  return picture_info;
}

StdVideoEncodeAV1ReferenceInfo ReferenceInfo(StdVideoAV1FrameType frame_type,
                                             uint8_t order_hint) {
  return StdVideoEncodeAV1ReferenceInfo{
      .flags = {.disable_frame_end_update_cdf = 0, .segmentation_enabled = 0},
      .RefFrameId = 0,
      .frame_type = frame_type,
      .OrderHint = order_hint,
      .reserved1 = {},
      .pExtensionHeader = nullptr,
  };
}

VkVideoEncodeAV1DpbSlotInfoKHR DpbSlotInfo(
    const StdVideoEncodeAV1ReferenceInfo* reference_info) {
  return VkVideoEncodeAV1DpbSlotInfoKHR{
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_DPB_SLOT_INFO_KHR,
      .pNext = nullptr,
      .pStdReferenceInfo = reference_info,
  };
}

}  // namespace

Av1DpbPingPong::Av1DpbPingPong(uint32_t slot_count, bool anchor_on_keyframe)
    : slot_count_(std::clamp<uint32_t>(
          slot_count, 1u, static_cast<uint32_t>(STD_VIDEO_AV1_NUM_REF_FRAMES))),
      anchor_on_keyframe_(anchor_on_keyframe) {}

int32_t Av1DpbPingPong::SetupSlot(bool key_frame) const {
  if (key_frame || !reference_slot_.has_value()) {
    return 0;
  }
  return (*reference_slot_ + 1) % static_cast<int32_t>(slot_count_);
}

void Av1DpbPingPong::Commit(bool key_frame, uint8_t order_hint) {
  const int32_t slot = SetupSlot(key_frame);
  if (key_frame) {
    ref_order_hints_.fill(order_hint);
  } else {
    ref_order_hints_[slot] = order_hint;
  }
  if (key_frame || !anchor_on_keyframe_) {
    reference_slot_ = slot;
    reference_order_hint_ = order_hint;
    reference_frame_type_ = key_frame ? STD_VIDEO_AV1_FRAME_TYPE_KEY
                                      : STD_VIDEO_AV1_FRAME_TYPE_INTER;
  }
}

VulkanRateControlChain::VulkanRateControlChain(
    const VulkanAv1EncodeConfig& config, VulkanRateControlState rate)
    : av1_layer_(QIndexLayerInfo(config)), av1_info_(Av1RateControlInfo()) {
  const bool paced = IsPacedRateControlMode(config.rate_control_mode);
  const uint64_t max_bitrate = std::max<uint64_t>(1, config.max_bitrate_bps);
  const uint64_t average = std::clamp<uint64_t>(
      static_cast<uint64_t>(std::max(rate.bitrate_bps, 1)), 1, max_bitrate);
  // The constant bitrate mode requires the peak to equal the target.
  const uint64_t peak =
      config.rate_control_mode == VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR
          ? std::min<uint64_t>(average * kVbrPeakPercent / 100, max_bitrate)
          : average;

  layer_ = VkVideoEncodeRateControlLayerInfoKHR{
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR,
      .pNext = &av1_layer_,
      .averageBitrate = average,
      .maxBitrate = peak,
      .frameRateNumerator = std::max(1u, rate.framerate),
      .frameRateDenominator = 1,
  };
  info_ = VkVideoEncodeRateControlInfoKHR{
      .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR,
      .pNext = paced ? static_cast<const void*>(&av1_info_) : nullptr,
      .flags = 0,
      .rateControlMode = config.rate_control_mode,
      .layerCount = paced ? 1u : 0u,
      .pLayers = paced ? &layer_ : nullptr,
      .virtualBufferSizeInMs = paced ? config.vbv_buffer_size_ms : 0,
      .initialVirtualBufferSizeInMs = paced ? config.vbv_initial_size_ms : 0,
  };
}

Av1SequenceHeaderInfo::Av1SequenceHeaderInfo(
    const VulkanAv1EncodeConfig& config)
    : color_config_(Bt709ColorConfig()),
      sequence_header_(SequenceHeader(config, &color_config_)),
      operating_point_(OperatingPoint(config.level)) {}

Av1PictureInfo::Av1PictureInfo(const VulkanAv1EncodeConfig& config,
                               const Av1DpbPingPong& dpb, bool key_frame,
                               uint8_t order_hint)
    : tile_info_(BuildTileInfo(config, mi_col_starts_, mi_row_starts_,
                               width_in_sbs_minus_1_, height_in_sbs_minus_1_)),
      quantization_(Quantization(config.q_index)),
      loop_filter_{},
      cdef_{},
      picture_info_(StdPictureInfo(config, dpb, key_frame, order_hint,
                                   &tile_info_, &quantization_, &loop_filter_,
                                   &cdef_)),
      av1_picture_info_(
          EncodePictureInfo(config, dpb, key_frame, &picture_info_)),
      setup_reference_info_(
          ReferenceInfo(picture_info_.frame_type, order_hint)),
      setup_dpb_slot_info_(DpbSlotInfo(&setup_reference_info_)),
      reference_info_(
          ReferenceInfo(dpb.ReferenceFrameType(), dpb.ReferenceOrderHint())),
      reference_dpb_slot_info_(DpbSlotInfo(&reference_info_)) {}

}  // namespace cuttlefish
