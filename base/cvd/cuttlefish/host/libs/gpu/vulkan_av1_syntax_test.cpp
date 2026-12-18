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

#include <stdint.h>

#include <optional>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "vk_video/vulkan_video_codec_av1std.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"

namespace cuttlefish {
namespace {

using ::testing::Each;
using ::testing::ElementsAreArray;

VulkanAv1EncodeConfig Config1080p() {
  return VulkanAv1EncodeConfig{
      .width = 1920,
      .height = 1080,
      .coded_extent = {1920, 1088},
      .image_extent = {1920, 1088},
      .q_index = 128,
      .dpb_slots = 2,
      .inter_frames_supported = true,
      .use_128x128_superblock = false,
      .level = STD_VIDEO_AV1_LEVEL_4_0,
      .tile_cols = 1,
      .tile_rows = 1,
      .rate_control_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
      .max_bitrate_bps = 50000000,
      .min_q_index = 1,
      .max_q_index = 255,
      .vbv_buffer_size_ms = 200,
      .vbv_initial_size_ms = 200,
  };
}

TEST(Av1DpbPingPongTest, StartsWithNoReference) {
  const Av1DpbPingPong dpb(2);
  EXPECT_EQ(dpb.ReferenceSlot(), std::nullopt);
  EXPECT_EQ(dpb.SetupSlot(true), 0);
  EXPECT_EQ(dpb.SetupSlot(false), 0);
}

TEST(Av1DpbPingPongTest, AlternatesBetweenTheTwoSlots) {
  Av1DpbPingPong dpb(2);

  dpb.Commit(true, 0);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(dpb.SetupSlot(false), 1);

  dpb.Commit(false, 1);
  EXPECT_EQ(dpb.ReferenceSlot(), 1);
  EXPECT_EQ(dpb.ReferenceOrderHint(), 1);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_INTER);
  EXPECT_EQ(dpb.SetupSlot(false), 0);

  dpb.Commit(false, 2);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.SetupSlot(false), 1);
}

TEST(Av1DpbPingPongTest, TracksReferenceOrderHints) {
  Av1DpbPingPong dpb(2);

  dpb.Commit(true, 7);
  EXPECT_THAT(dpb.RefOrderHints(), Each(7));

  dpb.Commit(false, 8);
  EXPECT_EQ(dpb.RefOrderHints()[1], 8);
  EXPECT_EQ(dpb.RefOrderHints()[0], 7);

  dpb.Commit(false, 9);
  EXPECT_EQ(dpb.RefOrderHints()[0], 9);
  EXPECT_EQ(dpb.RefOrderHints()[1], 8);
}

TEST(Av1DpbPingPongTest, AKeyFrameStartsOverFromSlotZero) {
  Av1DpbPingPong dpb(2);
  dpb.Commit(true, 0);
  dpb.Commit(false, 1);
  EXPECT_EQ(dpb.ReferenceSlot(), 1);

  EXPECT_EQ(dpb.SetupSlot(true), 0);
  dpb.Commit(true, 2);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_THAT(dpb.RefOrderHints(), Each(2));
}

TEST(Av1DpbPingPongTest, HandlesASingleSlot) {
  Av1DpbPingPong dpb(1);
  dpb.Commit(true, 0);
  EXPECT_EQ(dpb.SetupSlot(false), 0);
}

TEST(Av1DpbPingPongTest, ClampsSlotCountToAv1ReferenceFrameLimit) {
  Av1DpbPingPong dpb(STD_VIDEO_AV1_NUM_REF_FRAMES + 4);
  dpb.Commit(true, 0);
  for (uint8_t i = 1; i <= STD_VIDEO_AV1_NUM_REF_FRAMES + 4; i++) {
    const int32_t setup = dpb.SetupSlot(false);
    EXPECT_GE(setup, 0);
    EXPECT_LT(setup, static_cast<int32_t>(STD_VIDEO_AV1_NUM_REF_FRAMES));
    dpb.Commit(false, i);
  }
}

TEST(Av1DpbPingPongTest, AnchorsInterReferenceOnKeyFrameSlotWhenEnabled) {
  Av1DpbPingPong dpb(2, /*anchor_on_keyframe=*/true);

  dpb.Commit(true, 7);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceOrderHint(), 7);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(dpb.SetupSlot(false), 1);
  EXPECT_THAT(dpb.RefOrderHints(), Each(7));

  dpb.Commit(false, 8);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceOrderHint(), 7);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(dpb.SetupSlot(false), 1);
  EXPECT_EQ(dpb.RefOrderHints()[0], 7);
  EXPECT_EQ(dpb.RefOrderHints()[1], 8);

  dpb.Commit(false, 9);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceOrderHint(), 7);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(dpb.SetupSlot(false), 1);
  EXPECT_EQ(dpb.RefOrderHints()[0], 7);
  EXPECT_EQ(dpb.RefOrderHints()[1], 9);

  EXPECT_EQ(dpb.SetupSlot(true), 0);
  dpb.Commit(true, 10);
  EXPECT_EQ(dpb.ReferenceSlot(), 0);
  EXPECT_EQ(dpb.ReferenceOrderHint(), 10);
  EXPECT_EQ(dpb.ReferenceFrameType(), STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_THAT(dpb.RefOrderHints(), Each(10));
}

TEST(VulkanRateControlChainTest, CbrSetsEqualAverageAndPeakBitrate) {
  const VulkanAv1EncodeConfig config = Config1080p();
  const VulkanRateControlChain chain(
      config, VulkanRateControlState{.bitrate_bps = 4000000, .framerate = 60});
  const VkVideoEncodeRateControlInfoKHR& info = chain.info();

  EXPECT_EQ(info.rateControlMode,
            VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR);
  ASSERT_EQ(info.layerCount, 1u);
  ASSERT_NE(info.pLayers, nullptr);
  EXPECT_EQ(info.pLayers[0].averageBitrate, 4000000u);
  EXPECT_EQ(info.pLayers[0].maxBitrate, 4000000u);
  EXPECT_EQ(info.pLayers[0].frameRateNumerator, 60u);
  EXPECT_EQ(info.virtualBufferSizeInMs, 200u);
  EXPECT_EQ(info.initialVirtualBufferSizeInMs, 200u);
}

TEST(VulkanRateControlChainTest, VbrAppliesPeakAllowanceClampedToMaxBitrate) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.rate_control_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
  config.max_bitrate_bps = 5000000;
  const VulkanRateControlChain chain(
      config, VulkanRateControlState{.bitrate_bps = 4000000, .framerate = 30});

  ASSERT_EQ(chain.info().layerCount, 1u);
  EXPECT_EQ(chain.info().pLayers[0].averageBitrate, 4000000u);
  EXPECT_EQ(chain.info().pLayers[0].maxBitrate, 5000000u);
}

TEST(VulkanRateControlChainTest, DisabledModeOmitsLayersAndVbv) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.rate_control_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
  const VulkanRateControlChain chain(
      config, VulkanRateControlState{.bitrate_bps = 4000000, .framerate = 30});

  EXPECT_EQ(chain.info().layerCount, 0u);
  EXPECT_EQ(chain.info().pLayers, nullptr);
  EXPECT_EQ(chain.info().virtualBufferSizeInMs, 0u);
}

TEST(Av1PictureInfoTest, KeyFrameRefreshesEveryBuffer) {
  const Av1DpbPingPong dpb(2);
  const Av1PictureInfo picture(Config1080p(), dpb, /*key_frame=*/true,
                               /*order_hint=*/0);
  const StdVideoEncodeAV1PictureInfo& std_info =
      *picture.info().pStdPictureInfo;

  EXPECT_EQ(std_info.frame_type, STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(std_info.order_hint, 0);
  EXPECT_EQ(std_info.flags.render_and_frame_size_different, 1u);
  EXPECT_EQ(std_info.render_width_minus_1, 1919u);
  EXPECT_EQ(std_info.render_height_minus_1, 1079u);
  EXPECT_EQ(std_info.refresh_frame_flags, 0xff);
  EXPECT_THAT(std_info.ref_frame_idx, Each(-1));
  EXPECT_THAT(std_info.ref_order_hint, Each(0));
  EXPECT_EQ(picture.info().predictionMode,
            VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_INTRA_ONLY_KHR);
  EXPECT_EQ(picture.info().constantQIndex, 0u);
  EXPECT_THAT(picture.info().referenceNameSlotIndices, Each(-1));
}

TEST(Av1PictureInfoTest, InterFrameRefreshesItsSetupSlotOnly) {
  Av1DpbPingPong dpb(2);
  dpb.Commit(/*key_frame=*/true, /*order_hint=*/5);
  dpb.Commit(/*key_frame=*/false, /*order_hint=*/6);
  // Slot 1 now holds order_hint=6 (INTER), next setup slot is 0.
  dpb.Commit(/*key_frame=*/false, /*order_hint=*/6);
  // Slot 0 now holds order_hint=6 (INTER), next setup slot is 1.

  const Av1PictureInfo picture(Config1080p(), dpb, /*key_frame=*/false,
                               /*order_hint=*/7);
  const StdVideoEncodeAV1PictureInfo& std_info =
      *picture.info().pStdPictureInfo;

  EXPECT_EQ(std_info.frame_type, STD_VIDEO_AV1_FRAME_TYPE_INTER);
  EXPECT_EQ(std_info.order_hint, 7);
  EXPECT_EQ(std_info.refresh_frame_flags, 1u << 1);
  EXPECT_THAT(std_info.ref_frame_idx, Each(0));
  EXPECT_THAT(std_info.ref_order_hint, ElementsAreArray(dpb.RefOrderHints()));
  EXPECT_EQ(picture.info().predictionMode,
            VK_VIDEO_ENCODE_AV1_PREDICTION_MODE_SINGLE_REFERENCE_KHR);
  EXPECT_EQ(picture.info().referenceNameSlotIndices[0], 0);
}

TEST(Av1PictureInfoTest, SlotInfoCarriesFrameTypeAndOrderHint) {
  Av1DpbPingPong dpb(2);
  dpb.Commit(/*key_frame=*/true, /*order_hint=*/5);
  dpb.Commit(/*key_frame=*/false, /*order_hint=*/6);

  const Av1PictureInfo picture(Config1080p(), dpb, /*key_frame=*/false,
                               /*order_hint=*/7);

  const StdVideoEncodeAV1ReferenceInfo& setup =
      *picture.setup_slot_info().pStdReferenceInfo;
  EXPECT_EQ(setup.frame_type, STD_VIDEO_AV1_FRAME_TYPE_INTER);
  EXPECT_EQ(setup.OrderHint, 7);

  const StdVideoEncodeAV1ReferenceInfo& reference =
      *picture.reference_slot_info().pStdReferenceInfo;
  EXPECT_EQ(reference.frame_type, STD_VIDEO_AV1_FRAME_TYPE_INTER);
  EXPECT_EQ(reference.OrderHint, 6);
}

TEST(Av1PictureInfoTest, AnchoredInterFrameReferencesKeyFrameSlotInfo) {
  Av1DpbPingPong dpb(2, /*anchor_on_keyframe=*/true);
  dpb.Commit(/*key_frame=*/true, /*order_hint=*/5);
  dpb.Commit(/*key_frame=*/false, /*order_hint=*/6);

  const Av1PictureInfo picture(Config1080p(), dpb, /*key_frame=*/false,
                               /*order_hint=*/7);

  const StdVideoEncodeAV1PictureInfo& std_info =
      *picture.info().pStdPictureInfo;
  EXPECT_EQ(std_info.refresh_frame_flags, 1u << 1);
  EXPECT_THAT(std_info.ref_frame_idx, Each(0));
  EXPECT_EQ(picture.info().referenceNameSlotIndices[0], 0);

  const StdVideoEncodeAV1ReferenceInfo& setup =
      *picture.setup_slot_info().pStdReferenceInfo;
  EXPECT_EQ(setup.frame_type, STD_VIDEO_AV1_FRAME_TYPE_INTER);
  EXPECT_EQ(setup.OrderHint, 7);

  const StdVideoEncodeAV1ReferenceInfo& reference =
      *picture.reference_slot_info().pStdReferenceInfo;
  EXPECT_EQ(reference.frame_type, STD_VIDEO_AV1_FRAME_TYPE_KEY);
  EXPECT_EQ(reference.OrderHint, 5);
}

TEST(Av1PictureInfoTest, SetsConstantQIndexOnlyWhenRateControlDisabled) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.rate_control_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
  config.q_index = 96;

  const Av1DpbPingPong dpb(2);
  const Av1PictureInfo picture(config, dpb, /*key_frame=*/true,
                               /*order_hint=*/0);
  EXPECT_EQ(picture.info().constantQIndex, 96u);
}

TEST(Av1PictureInfoTest, PointsAtItsOwnStructures) {
  const Av1DpbPingPong dpb(2);
  const Av1PictureInfo picture(Config1080p(), dpb, /*key_frame=*/true,
                               /*order_hint=*/0);
  const StdVideoEncodeAV1PictureInfo& std_info =
      *picture.info().pStdPictureInfo;

  ASSERT_NE(std_info.pTileInfo, nullptr);
  EXPECT_EQ(std_info.pTileInfo->TileCols, 1);
  EXPECT_EQ(std_info.pTileInfo->TileRows, 1);
  ASSERT_NE(std_info.pTileInfo->pMiColStarts, nullptr);
  ASSERT_NE(std_info.pTileInfo->pWidthInSbsMinus1, nullptr);
  EXPECT_EQ(std_info.pTileInfo->pMiColStarts[0], 0);
  EXPECT_EQ(std_info.pTileInfo->pWidthInSbsMinus1[0], 29);  // 1920 / 64 - 1
  EXPECT_NE(std_info.pQuantization, nullptr);
  EXPECT_NE(std_info.pLoopFilter, nullptr);
  EXPECT_NE(std_info.pCDEF, nullptr);
}

TEST(Av1PictureInfoTest, PopulatesMultiColumnTiles) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.tile_cols = 2;
  const Av1DpbPingPong dpb(2);
  const Av1PictureInfo picture(config, dpb, /*key_frame=*/true,
                               /*order_hint=*/0);
  const StdVideoAV1TileInfo& tile = *picture.info().pStdPictureInfo->pTileInfo;

  EXPECT_EQ(tile.TileCols, 2);
  EXPECT_EQ(tile.TileRows, 1);
  EXPECT_EQ(tile.pMiColStarts[0], 0);
  EXPECT_EQ(tile.pWidthInSbsMinus1[0], 14);
  EXPECT_EQ(tile.pMiColStarts[1], 15 * 16);
  EXPECT_EQ(tile.pWidthInSbsMinus1[1], 14);
}

TEST(Av1PictureInfoTest,
     ClearsRenderSizeDifferentWhenCodedMatchesVisibleExtent) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.width = 720;
  config.height = 1348;
  config.coded_extent = {720, 1348};
  config.image_extent = {720, 1352};

  const Av1DpbPingPong dpb(2);
  const Av1PictureInfo picture(config, dpb, /*key_frame=*/true,
                               /*order_hint=*/0);
  const StdVideoEncodeAV1PictureInfo& std_info =
      *picture.info().pStdPictureInfo;
  EXPECT_EQ(std_info.flags.render_and_frame_size_different, 0u);
  EXPECT_EQ(std_info.render_width_minus_1, 0u);
  EXPECT_EQ(std_info.render_height_minus_1, 0u);
}

TEST(Av1SequenceHeaderInfoTest, FrameSizeFieldsCoverTheCodedExtent) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.use_128x128_superblock = true;
  const Av1SequenceHeaderInfo info(config);
  const StdVideoAV1SequenceHeader& header = info.sequence_header();

  EXPECT_EQ(header.frame_width_bits_minus_1, 10);
  EXPECT_EQ(header.frame_height_bits_minus_1, 10);
  EXPECT_EQ(header.max_frame_width_minus_1, 1919);
  EXPECT_EQ(header.max_frame_height_minus_1, 1087);
  EXPECT_EQ(header.flags.use_128x128_superblock, 1u);
  EXPECT_EQ(header.order_hint_bits_minus_1, kAv1OrderHintBits - 1);
  EXPECT_EQ(header.pTimingInfo, nullptr);
  ASSERT_NE(header.pColorConfig, nullptr);
  EXPECT_EQ(header.pColorConfig->BitDepth, 8);
  EXPECT_EQ(info.operating_point().seq_level_idx,
            static_cast<uint8_t>(STD_VIDEO_AV1_LEVEL_4_0));
}

TEST(Av1SequenceHeaderInfoTest, HandlesOnePixelExtentWithoutUnderflow) {
  VulkanAv1EncodeConfig config = Config1080p();
  config.coded_extent = {1, 1};
  const Av1SequenceHeaderInfo info(config);
  EXPECT_EQ(info.sequence_header().frame_width_bits_minus_1, 0);
  EXPECT_EQ(info.sequence_header().frame_height_bits_minus_1, 0);
}

}  // namespace
}  // namespace cuttlefish
