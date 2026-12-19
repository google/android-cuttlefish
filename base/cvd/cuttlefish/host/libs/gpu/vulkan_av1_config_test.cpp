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

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "vk_video/vulkan_video_codec_av1std.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

VulkanAv1Capabilities FilledCapabilities() {
  return VulkanAv1Capabilities{
      .min_bitstream_buffer_size_alignment = 256,
      .min_coded_extent = {64, 64},
      .max_coded_extent = {8192, 8192},
      .max_dpb_slots = 8,
      .max_active_reference_pictures = 1,
      .rate_control_modes = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR |
                            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR,
      .max_rate_control_layers = 1,
      .max_bitrate_bps = 50000000,
      .max_quality_levels = 4,
      .max_level = STD_VIDEO_AV1_LEVEL_6_0,
      .coded_picture_alignment = {64, 16},
      .max_tiles = {4, 4},
      .superblock_sizes = VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_64_BIT_KHR,
      .max_single_reference_count = 1,
      .single_reference_name_mask = 1,
      .min_q_index = 1,
      .max_q_index = 255,
      .supports_timeline_semaphore = true,
      .supports_gpu_image_conversion = true,
      .max_storage_buffer_range = 128u * 1024u * 1024u,
  };
}

VulkanAv1EncodeOptions Options1080p() {
  return VulkanAv1EncodeOptions{
      .virtual_buffer_size_ms = 200,
      .initial_virtual_buffer_size_ms = 500,
      .quality_level = 9,
  };
}

TEST(SelectRateControlModeTest, PrefersCbr) {
  const VkVideoEncodeRateControlModeFlagsKHR all =
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR |
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR |
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;

  EXPECT_EQ(SelectRateControlMode(all),
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR);
}

TEST(SelectRateControlModeTest, FallsBackFromCbrToVbr) {
  EXPECT_EQ(
      SelectRateControlMode(VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR |
                            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR),
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR);
}

TEST(SelectRateControlModeTest, FallsBackFromCbrToConstantQIndex) {
  EXPECT_EQ(
      SelectRateControlMode(VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR),
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR);
}

TEST(SelectRateControlModeTest, UsesTheDriverDefaultWhenNothingIsOffered) {
  EXPECT_EQ(SelectRateControlMode(0),
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR);
}

TEST(AlignedImageExtentTest, PadsHeightOnSixtyFourBySixtyFour) {
  const VkExtent2D extent = AlignedImageExtent(1920, 1080, VkExtent2D{64, 64});
  EXPECT_EQ(extent.width, 1920u);
  EXPECT_EQ(extent.height, 1088u);
}

TEST(AlignedImageExtentTest, PadsHeightOnSixtyFourBySixteen) {
  const VkExtent2D extent = AlignedImageExtent(1920, 1080, VkExtent2D{64, 16});
  EXPECT_EQ(extent.width, 1920u);
  EXPECT_EQ(extent.height, 1088u);
}

TEST(AlignedImageExtentTest, PadsBothAxes) {
  const VkExtent2D extent = AlignedImageExtent(720, 480, VkExtent2D{64, 64});
  EXPECT_EQ(extent.width, 768u);
  EXPECT_EQ(extent.height, 512u);
}

TEST(AlignedImageExtentTest, PadsHeightOnlyWhenWidthIsAligned) {
  const VkExtent2D extent = AlignedImageExtent(1280, 720, VkExtent2D{64, 64});
  EXPECT_EQ(extent.width, 1280u);
  EXPECT_EQ(extent.height, 768u);
}

TEST(AlignedImageExtentTest, KeepsAlreadyAlignedSizes) {
  const VkExtent2D extent = AlignedImageExtent(1920, 1080, VkExtent2D{8, 2});
  EXPECT_EQ(extent.width, 1920u);
  EXPECT_EQ(extent.height, 1080u);
}

// 4:2:0 needs even dimensions whatever the driver reports.
TEST(AlignedImageExtentTest, RoundsOddSizesToEven) {
  const VkExtent2D extent = AlignedImageExtent(641, 361, VkExtent2D{1, 1});
  EXPECT_EQ(extent.width, 642u);
  EXPECT_EQ(extent.height, 362u);
}

// An odd driver alignment must still satisfy both the alignment and even 4:2:0.
TEST(AlignedImageExtentTest, PreservesOddDriverAlignmentWithLcm) {
  const VkExtent2D extent = AlignedImageExtent(10, 10, VkExtent2D{3, 5});
  EXPECT_EQ(extent.width, 12u);
  EXPECT_EQ(extent.height, 10u);
}

TEST(ResolveVulkanAv1EncodeConfigTest, SettlesAgainstTheCapabilities) {
  const Result<VulkanAv1EncodeConfig> config = ResolveVulkanAv1EncodeConfig(
      FilledCapabilities(), 1920, 1080, Options1080p());
  ASSERT_THAT(config, IsOk());

  EXPECT_EQ(config->width, 1920u);
  EXPECT_EQ(config->height, 1080u);
  EXPECT_EQ(config->coded_extent.width, 1920u);
  EXPECT_EQ(config->coded_extent.height, 1088u);
  EXPECT_EQ(config->image_extent.width, 1920u);
  EXPECT_EQ(config->image_extent.height, 1088u);
  EXPECT_EQ(config->q_index, 128u);
  EXPECT_EQ(config->dpb_slots, 2u);
  EXPECT_TRUE(config->inter_frames_supported);
  EXPECT_FALSE(config->anchor_dpb_on_keyframe);
  EXPECT_FALSE(config->use_128x128_superblock);
  EXPECT_EQ(config->level, STD_VIDEO_AV1_LEVEL_4_0);
  EXPECT_EQ(config->tile_cols, 2u);
  EXPECT_EQ(config->tile_rows, 1u);
  EXPECT_EQ(config->rate_control_mode,
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR);
  EXPECT_EQ(config->max_bitrate_bps, 50000000u);
  EXPECT_EQ(config->min_q_index, 1u);
  EXPECT_EQ(config->max_q_index, 255u);
  EXPECT_EQ(config->vbv_buffer_size_ms, 200u);
  EXPECT_EQ(config->vbv_initial_size_ms, 200u);
  EXPECT_EQ(config->quality_level, 3u);
  EXPECT_TRUE(config->use_timeline_semaphore);
  EXPECT_TRUE(config->use_gpu_image_conversion);
}

TEST(ResolveVulkanAv1EncodeConfigTest,
     ResolvesImageConversionModesAgainstCapabilities) {
  VulkanAv1Capabilities cpu_only = FilledCapabilities();
  cpu_only.supports_gpu_image_conversion = false;

  // kAuto falls back to CPU conversion when compute storage images are
  // unavailable.
  const Result<VulkanAv1EncodeConfig> auto_fallback =
      ResolveVulkanAv1EncodeConfig(cpu_only, 1920, 1080, Options1080p());
  ASSERT_THAT(auto_fallback, IsOk());
  EXPECT_FALSE(auto_fallback->use_gpu_image_conversion);

  // kCpu forces CPU conversion even when GPU conversion is supported.
  VulkanAv1EncodeOptions cpu_opts = Options1080p();
  cpu_opts.image_conversion_mode = VulkanImageConversionMode::kCpu;
  const Result<VulkanAv1EncodeConfig> forced_cpu =
      ResolveVulkanAv1EncodeConfig(FilledCapabilities(), 1920, 1080, cpu_opts);
  ASSERT_THAT(forced_cpu, IsOk());
  EXPECT_FALSE(forced_cpu->use_gpu_image_conversion);

  // kGpu succeeds when supported and fails when unsupported.
  VulkanAv1EncodeOptions gpu_opts = Options1080p();
  gpu_opts.image_conversion_mode = VulkanImageConversionMode::kGpu;
  const Result<VulkanAv1EncodeConfig> forced_gpu =
      ResolveVulkanAv1EncodeConfig(FilledCapabilities(), 1920, 1080, gpu_opts);
  ASSERT_THAT(forced_gpu, IsOk());
  EXPECT_TRUE(forced_gpu->use_gpu_image_conversion);

  EXPECT_THAT(ResolveVulkanAv1EncodeConfig(cpu_only, 1920, 1080, gpu_opts),
              IsError());

  // kAuto falls back to CPU when the frame's RGBA staging buffer exceeds
  // maxStorageBufferRange, while kGpu fails explicitly.
  VulkanAv1Capabilities small_ssbo = FilledCapabilities();
  small_ssbo.max_storage_buffer_range = 1024u * 1024u;
  const Result<VulkanAv1EncodeConfig> ssbo_auto =
      ResolveVulkanAv1EncodeConfig(small_ssbo, 1920, 1080, Options1080p());
  ASSERT_THAT(ssbo_auto, IsOk());
  EXPECT_FALSE(ssbo_auto->use_gpu_image_conversion);
  EXPECT_THAT(ResolveVulkanAv1EncodeConfig(small_ssbo, 1920, 1080, gpu_opts),
              IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, ResolvesSyncModesAgainstCapabilities) {
  VulkanAv1Capabilities no_timeline = FilledCapabilities();
  no_timeline.supports_timeline_semaphore = false;

  // kAuto falls back to binary when unsupported.
  const Result<VulkanAv1EncodeConfig> auto_fallback =
      ResolveVulkanAv1EncodeConfig(no_timeline, 1920, 1080, Options1080p());
  ASSERT_THAT(auto_fallback, IsOk());
  EXPECT_FALSE(auto_fallback->use_timeline_semaphore);

  // kBinary forces binary even when timeline is supported.
  VulkanAv1EncodeOptions binary_opts = Options1080p();
  binary_opts.sync_mode = VulkanFrameSyncMode::kBinary;
  const Result<VulkanAv1EncodeConfig> forced_binary =
      ResolveVulkanAv1EncodeConfig(FilledCapabilities(), 1920, 1080,
                                   binary_opts);
  ASSERT_THAT(forced_binary, IsOk());
  EXPECT_FALSE(forced_binary->use_timeline_semaphore);

  // kTimeline fails when device lacks timelineSemaphore support.
  VulkanAv1EncodeOptions timeline_opts = Options1080p();
  timeline_opts.sync_mode = VulkanFrameSyncMode::kTimeline;
  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(no_timeline, 1920, 1080, timeline_opts),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, Selects128x128SuperblockWhenOnlyOption) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.superblock_sizes =
      VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_128_BIT_KHR;

  const Result<VulkanAv1EncodeConfig> config =
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p());
  ASSERT_THAT(config, IsOk());
  EXPECT_TRUE(config->use_128x128_superblock);
}

TEST(ResolveVulkanAv1EncodeConfigTest, EncodesKeyFramesOnlyWithoutLastFrame) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.single_reference_name_mask = 0;

  const Result<VulkanAv1EncodeConfig> config =
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p());
  ASSERT_THAT(config, IsOk());
  EXPECT_FALSE(config->inter_frames_supported);
  EXPECT_FALSE(config->anchor_dpb_on_keyframe);
}

TEST(ResolveVulkanAv1EncodeConfigTest, AnchorsDpbOnKeyFrameOnlyForNvidia) {
  VulkanAv1Capabilities nvidia = FilledCapabilities();
  nvidia.vendor_id = 0x10de;
  const Result<VulkanAv1EncodeConfig> nvidia_config =
      ResolveVulkanAv1EncodeConfig(nvidia, 1920, 1080, Options1080p());
  ASSERT_THAT(nvidia_config, IsOk());
  EXPECT_TRUE(nvidia_config->anchor_dpb_on_keyframe);

  VulkanAv1Capabilities nvidia_intra_only = nvidia;
  nvidia_intra_only.single_reference_name_mask = 0;
  const Result<VulkanAv1EncodeConfig> intra_config =
      ResolveVulkanAv1EncodeConfig(nvidia_intra_only, 1920, 1080,
                                   Options1080p());
  ASSERT_THAT(intra_config, IsOk());
  EXPECT_FALSE(intra_config->anchor_dpb_on_keyframe);

  VulkanAv1Capabilities amd = FilledCapabilities();
  amd.vendor_id = 0x1002;
  const Result<VulkanAv1EncodeConfig> amd_config =
      ResolveVulkanAv1EncodeConfig(amd, 1920, 1080, Options1080p());
  ASSERT_THAT(amd_config, IsOk());
  EXPECT_FALSE(amd_config->anchor_dpb_on_keyframe);
}

TEST(ResolveVulkanAv1EncodeConfigTest, UsesPortraitLevelDimensionLimits) {
  // 1080x1920 exceeds Level 2.0/2.1 MaxVSize (1152/1584) and Level 3.0
  // MaxPicSize (665856), so it needs Level 4.0.
  const Result<VulkanAv1EncodeConfig> config = ResolveVulkanAv1EncodeConfig(
      FilledCapabilities(), 1080, 1920, Options1080p());
  ASSERT_THAT(config, IsOk());
  EXPECT_EQ(config->level, STD_VIDEO_AV1_LEVEL_4_0);
}

TEST(ResolveVulkanAv1EncodeConfigTest, EnforcesMultiTileColumnsAbove4096Width) {
  const Result<VulkanAv1EncodeConfig> config = ResolveVulkanAv1EncodeConfig(
      FilledCapabilities(), 5120, 1440, Options1080p());
  ASSERT_THAT(config, IsOk());
  EXPECT_GE(config->tile_cols, 2u);

  VulkanAv1Capabilities single_tile = FilledCapabilities();
  single_tile.max_tiles = {1, 1};
  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(single_tile, 5120, 1440, Options1080p()),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, RequiresPowerOfTwoTileCounts) {
  // 10240px width needs min_cols = 3, which rounds up to 4 uniform tile cols.
  VulkanAv1Capabilities three_col_caps = FilledCapabilities();
  three_col_caps.max_coded_extent = {16384, 8704};
  three_col_caps.max_tiles = {3, 4};
  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(three_col_caps, 10240, 1080, Options1080p()),
      IsError());

  VulkanAv1Capabilities four_col_caps = three_col_caps;
  four_col_caps.max_tiles = {4, 4};
  const Result<VulkanAv1EncodeConfig> four_col_config =
      ResolveVulkanAv1EncodeConfig(four_col_caps, 10240, 1080, Options1080p());
  ASSERT_THAT(four_col_config, IsOk());
  EXPECT_EQ(four_col_config->tile_cols, 4u);

  // 4096x5120 with max_cols = 1 needs min_rows = 3, rounding up to 4 tile rows.
  VulkanAv1Capabilities three_row_caps = FilledCapabilities();
  three_row_caps.max_coded_extent = {16384, 8704};
  three_row_caps.max_tiles = {1, 3};
  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(three_row_caps, 4096, 5120, Options1080p()),
      IsError());

  VulkanAv1Capabilities four_row_caps = three_row_caps;
  four_row_caps.max_tiles = {1, 4};
  const Result<VulkanAv1EncodeConfig> four_row_config =
      ResolveVulkanAv1EncodeConfig(four_row_caps, 4096, 5120, Options1080p());
  ASSERT_THAT(four_row_config, IsOk());
  EXPECT_EQ(four_row_config->tile_rows, 4u);
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsLevelAboveDriverMaxLevel) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.max_level = STD_VIDEO_AV1_LEVEL_3_0;

  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p()),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsZeroVbvForPacedRateControl) {
  VulkanAv1EncodeOptions options = Options1080p();
  options.virtual_buffer_size_ms = 0;

  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(FilledCapabilities(), 1920, 1080, options),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsFramesAboveTheMaximumExtent) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.max_coded_extent = {1280, 720};

  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p()),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsAnEmptyQIndexRange) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.min_q_index = 200;
  capabilities.max_q_index = 100;

  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p()),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsOutOfRangeQIndex) {
  VulkanAv1Capabilities capabilities = FilledCapabilities();
  capabilities.max_q_index = 256;

  EXPECT_THAT(
      ResolveVulkanAv1EncodeConfig(capabilities, 1920, 1080, Options1080p()),
      IsError());
}

TEST(ResolveVulkanAv1EncodeConfigTest,
     KeepsVisibleCodedExtentWhenAv1BlockRoundingSatisfiesAlignment) {
  // With 8x8 alignment, ceil_8(1348) == 1352 is already 8-aligned, so the AV1
  // coded frame size stays at the exact visible 720x1348 while the backing
  // NV12 image is allocated at 720x1352.
  VulkanAv1Capabilities align8 = FilledCapabilities();
  align8.coded_picture_alignment = {8, 8};
  const Result<VulkanAv1EncodeConfig> config_8x8 =
      ResolveVulkanAv1EncodeConfig(align8, 720, 1348, Options1080p());
  ASSERT_THAT(config_8x8, IsOk());
  EXPECT_EQ(config_8x8->coded_extent.width, 720u);
  EXPECT_EQ(config_8x8->coded_extent.height, 1348u);
  EXPECT_EQ(config_8x8->image_extent.width, 720u);
  EXPECT_EQ(config_8x8->image_extent.height, 1352u);

  // With 64x16 alignment, ceil_8(720) == 720 is not 64-aligned and
  // ceil_8(1348) == 1352 is not 16-aligned, so both coded and image extents
  // pad to 768x1360 to keep encoder and decoder block grids identical.
  VulkanAv1Capabilities align64x16 = FilledCapabilities();
  align64x16.coded_picture_alignment = {64, 16};
  const Result<VulkanAv1EncodeConfig> config_64x16 =
      ResolveVulkanAv1EncodeConfig(align64x16, 720, 1348, Options1080p());
  ASSERT_THAT(config_64x16, IsOk());
  EXPECT_EQ(config_64x16->coded_extent.width, 768u);
  EXPECT_EQ(config_64x16->coded_extent.height, 1360u);
  EXPECT_EQ(config_64x16->image_extent.width, 768u);
  EXPECT_EQ(config_64x16->image_extent.height, 1360u);

  // Odd visible dimensions round up to even for 4:2:0 NV12 without crossing an
  // 8-pixel AV1 block boundary.
  VulkanAv1Capabilities align1 = FilledCapabilities();
  align1.coded_picture_alignment = {1, 1};
  const Result<VulkanAv1EncodeConfig> config_odd_1x1 =
      ResolveVulkanAv1EncodeConfig(align1, 641, 361, Options1080p());
  ASSERT_THAT(config_odd_1x1, IsOk());
  EXPECT_EQ(config_odd_1x1->coded_extent.width, 642u);
  EXPECT_EQ(config_odd_1x1->coded_extent.height, 362u);
  EXPECT_EQ(config_odd_1x1->image_extent.width, 642u);
  EXPECT_EQ(config_odd_1x1->image_extent.height, 362u);

  const Result<VulkanAv1EncodeConfig> config_odd_8x8 =
      ResolveVulkanAv1EncodeConfig(align8, 641, 361, Options1080p());
  ASSERT_THAT(config_odd_8x8, IsOk());
  EXPECT_EQ(config_odd_8x8->coded_extent.width, 642u);
  EXPECT_EQ(config_odd_8x8->coded_extent.height, 362u);
  EXPECT_EQ(config_odd_8x8->image_extent.width, 648u);
  EXPECT_EQ(config_odd_8x8->image_extent.height, 368u);
}

TEST(ResolveVulkanAv1EncodeConfigTest, RejectsZeroDimensions) {
  EXPECT_THAT(ResolveVulkanAv1EncodeConfig(FilledCapabilities(), 0, 1080,
                                           Options1080p()),
              IsError());
}

}  // namespace
}  // namespace cuttlefish
