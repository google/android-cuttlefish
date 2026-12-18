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

#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <bit>
#include <ios>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>
#include <vector>

#include "absl/log/log.h"
#include "vk_video/vulkan_video_codec_av1std.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr const char* kRequiredDeviceExtensions[] = {
    VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,
    VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME,
    VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME,
};

// Two slots, one holding the reference and one taking the reconstructed
// picture, swapping every frame.
constexpr uint32_t kDpbSlots = 2;

// PCI vendor ID for NVIDIA GPUs, used to scope the Blackwell inter-frame DPB
// swizzle workaround without penalizing unaffected vendors.
// TODO: Narrow this by GPU architecture or driverVersion once NVIDIA ships a
// driver fix for Blackwell VK_KHR_video_encode_av1 inter-frame DPB writes.
constexpr uint32_t kNvidiaVendorId = 0x10de;

// Bytes per packed 32-bit RGBA/BGRA input pixel for GPU staging size checks.
constexpr uint64_t kRgbaBytesPerPixel = 4;

// Upper bound on in-flight frame slots per session.
constexpr uint32_t kMaxInFlightSlots = 8;

// Bit 0 of singleReferenceNameMask, the only reference name this encoder uses.
constexpr uint32_t kLastFrameNameBit = 1;

// Middle of the qindex range. Only the constant quality mode encodes with it.
constexpr uint32_t kDefaultQIndex = 128;

// AV1 base_q_idx is an 8-bit unsigned integer (0..255).
constexpr uint32_t kMaxAv1QIndex = 255;

// AV1 sequence header frame dimensions are encoded as uint16_t minus 1.
constexpr uint32_t kMaxAv1FrameDimension = 65536;

// AV1 Annex A tile limits.
constexpr uint32_t kAv1MaxTileWidth = 4096;
constexpr uint64_t kAv1MaxTileArea = 4096ull * 2304ull;

// Enable 2 tile columns at >= 1024px wide when supported so software decoders
// such as dav1d can decode columns in parallel.
constexpr uint32_t kMultiTileMinWidth = 1024;

struct Av1LevelLimit {
  uint64_t max_picture_size;
  uint32_t max_width;
  uint32_t max_height;
  StdVideoAV1Level level;
};

// AV1 specification Annex A.3 level limits (MaxPicSize, MaxHSize, MaxVSize).
constexpr Av1LevelLimit kAv1LevelLimits[] = {
    {147456, 2048, 1152, STD_VIDEO_AV1_LEVEL_2_0},
    {278784, 2816, 1584, STD_VIDEO_AV1_LEVEL_2_1},
    {665856, 4352, 2448, STD_VIDEO_AV1_LEVEL_3_0},
    {1065024, 5504, 3096, STD_VIDEO_AV1_LEVEL_3_1},
    {2359296, 6144, 3456, STD_VIDEO_AV1_LEVEL_4_0},
    {8912896, 8192, 4352, STD_VIDEO_AV1_LEVEL_5_0},
    {35651584, 16384, 8704, STD_VIDEO_AV1_LEVEL_6_0},
};

bool HasCompatibleNv12Format(const std::vector<VulkanVideoFormatSpec>& formats,
                             VkImageUsageFlags required_usage) {
  return std::ranges::any_of(
      formats, [required_usage](const VulkanVideoFormatSpec& spec) -> bool {
        return spec.format == kVulkanAv1EncodeFormat &&
               spec.image_type == VK_IMAGE_TYPE_2D &&
               spec.tiling == VK_IMAGE_TILING_OPTIMAL &&
               (spec.usage_flags & required_usage) == required_usage;
      });
}

uint64_t RoundUpToLcm2(uint32_t value, uint32_t alignment) {
  const uint64_t step =
      std::lcm<uint64_t>(std::max<uint32_t>(1u, alignment), 2u);
  const uint64_t v = static_cast<uint64_t>(value);
  return ((v + step - 1) / step) * step;
}

// AV1 codes frames on an 8x8 block grid (MiCols = 2 * ((w + 7) >> 3),
// MiRows = 2 * ((h + 7) >> 3)), so up to 7 pixels of right/bottom cropping are
// native without changing the block grid. Round odd visible dimensions up to
// even so 4:2:0 NV12 codedExtent is always even (which never crosses an 8-pixel
// boundary). When rounding up to 8 already satisfies `alignment` (true for
// every dimension whenever alignment <= 8), declare that even visible dimension
// so decoders do not receive extra alignment rows. When `alignment` is larger
// (e.g. 16 or 64), pad to lcm(2, alignment) so encoder and decoder block grids
// match; AV1 has no native crop beyond 8x8, so receivers/decoders will see the
// padded size in that case.
uint64_t CodedAxisDimension(uint32_t visible, uint32_t alignment) {
  const uint64_t align = std::max<uint32_t>(1u, alignment);
  const uint64_t even_visible =
      ((static_cast<uint64_t>(visible) + 1u) / 2u) * 2u;
  const uint64_t av1_block_aligned = ((even_visible + 7u) / 8u) * 8u;
  if (av1_block_aligned % align == 0) {
    return even_visible;
  }
  return RoundUpToLcm2(visible, alignment);
}

struct ResolvedExtents {
  VkExtent2D coded_extent = {};
  VkExtent2D image_extent = {};
};

Result<ResolvedExtents> ResolveExtents(
    const VulkanAv1Capabilities& capabilities, uint32_t width,
    uint32_t height) {
  const uint64_t image_width =
      RoundUpToLcm2(width, capabilities.coded_picture_alignment.width);
  const uint64_t image_height =
      RoundUpToLcm2(height, capabilities.coded_picture_alignment.height);
  CF_EXPECT_LE(image_width, kMaxAv1FrameDimension,
               "Image width exceeds AV1 maximum");
  CF_EXPECT_LE(image_height, kMaxAv1FrameDimension,
               "Image height exceeds AV1 maximum");

  const uint64_t coded_width =
      CodedAxisDimension(width, capabilities.coded_picture_alignment.width);
  const uint64_t coded_height =
      CodedAxisDimension(height, capabilities.coded_picture_alignment.height);
  CF_EXPECT_LE(coded_width, image_width,
               "Coded width exceeds backing image width");
  CF_EXPECT_LE(coded_height, image_height,
               "Coded height exceeds backing image height");

  const VkExtent2D coded_extent = {
      .width = static_cast<uint32_t>(coded_width),
      .height = static_cast<uint32_t>(coded_height),
  };
  const VkExtent2D image_extent = {
      .width = static_cast<uint32_t>(image_width),
      .height = static_cast<uint32_t>(image_height),
  };
  CF_EXPECT_LE(image_extent.width, capabilities.max_coded_extent.width,
               "Image width above the maximum coded extent");
  CF_EXPECT_LE(image_extent.height, capabilities.max_coded_extent.height,
               "Image height above the maximum coded extent");
  CF_EXPECT_GE(coded_extent.width, capabilities.min_coded_extent.width,
               "Coded width below the minimum coded extent");
  CF_EXPECT_GE(coded_extent.height, capabilities.min_coded_extent.height,
               "Coded height below the minimum coded extent");
  return ResolvedExtents{
      .coded_extent = coded_extent,
      .image_extent = image_extent,
  };
}

Result<bool> SelectSuperblockSize(
    VkVideoEncodeAV1SuperblockSizeFlagsKHR supported) {
  if ((supported & VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_64_BIT_KHR) != 0) {
    return false;
  }
  if ((supported & VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_128_BIT_KHR) != 0) {
    return true;
  }
  return CF_ERR("Driver supports neither 64x64 nor 128x128 AV1 superblocks");
}

Result<StdVideoAV1Level> SelectAv1Level(VkExtent2D coded_extent,
                                        StdVideoAV1Level max_level) {
  const uint64_t picture_size =
      static_cast<uint64_t>(coded_extent.width) * coded_extent.height;
  StdVideoAV1Level selected = STD_VIDEO_AV1_LEVEL_7_0;
  for (const Av1LevelLimit& limit : kAv1LevelLimits) {
    if (picture_size <= limit.max_picture_size &&
        coded_extent.width <= limit.max_width &&
        coded_extent.height <= limit.max_height) {
      selected = limit.level;
      break;
    }
  }
  CF_EXPECT_LE(selected, max_level,
               "Coded extent " << coded_extent.width << "x"
                               << coded_extent.height << " requires AV1 level "
                               << selected << " above driver max_level "
                               << max_level);
  return selected;
}

struct TileLayout {
  uint32_t cols = 1;
  uint32_t rows = 1;
};

Result<TileLayout> SelectTileLayout(VkExtent2D coded_extent,
                                    bool use_128x128_superblock,
                                    VkExtent2D max_tiles) {
  const uint32_t max_cols =
      std::min<uint32_t>(max_tiles.width, STD_VIDEO_AV1_MAX_TILE_COLS);
  const uint32_t max_rows =
      std::min<uint32_t>(max_tiles.height, STD_VIDEO_AV1_MAX_TILE_ROWS);
  CF_EXPECT_GT(max_cols, 0u, "Driver reports zero max tile columns");
  CF_EXPECT_GT(max_rows, 0u, "Driver reports zero max tile rows");

  const uint32_t sb_size = use_128x128_superblock ? 128u : 64u;
  const uint32_t sb_cols = (coded_extent.width + sb_size - 1) / sb_size;
  const uint32_t sb_rows = (coded_extent.height + sb_size - 1) / sb_size;

  const uint32_t min_cols =
      (coded_extent.width + kAv1MaxTileWidth - 1) / kAv1MaxTileWidth;
  // BuildTileInfo emits uniform_tile_spacing_flag = 1, which per AV1 §5.9.15
  // requires power-of-two tile column and row counts.
  uint32_t cols = std::bit_ceil(std::max<uint32_t>(1u, min_cols));
  if (cols == 1u && coded_extent.width >= kMultiTileMinWidth &&
      max_cols >= 2u && sb_cols >= 2u) {
    cols = 2u;
  }
  CF_EXPECT_LE(cols, max_cols,
               "Frame width requires more tile columns than driver max_tiles");
  CF_EXPECT_LE(cols, sb_cols,
               "Required tile columns exceed superblock columns");

  const uint32_t tile_width_sbs = (sb_cols + cols - 1) / cols;
  const uint64_t tile_width_px = std::min<uint64_t>(
      coded_extent.width, static_cast<uint64_t>(tile_width_sbs) * sb_size);
  const uint64_t max_tile_height = std::max<uint64_t>(
      1u, kAv1MaxTileArea / std::max<uint64_t>(1u, tile_width_px));
  const uint32_t min_rows = static_cast<uint32_t>(
      (coded_extent.height + max_tile_height - 1) / max_tile_height);
  const uint32_t rows = std::bit_ceil(std::max<uint32_t>(1u, min_rows));
  CF_EXPECT_LE(rows, max_rows,
               "Frame area requires more tile rows than driver max_tiles");
  CF_EXPECT_LE(rows, sb_rows, "Required tile rows exceed superblock rows");

  return TileLayout{.cols = cols, .rows = rows};
}

Result<bool> ResolveUseTimelineSemaphore(VulkanFrameSyncMode mode,
                                         bool supported) {
  switch (mode) {
    case VulkanFrameSyncMode::kAuto:
      return supported;
    case VulkanFrameSyncMode::kBinary:
      return false;
    case VulkanFrameSyncMode::kTimeline:
      CF_EXPECT(bool{supported},
                "Timeline semaphore sync mode requested, but physical device "
                "does not support timelineSemaphore");
      return true;
  }
  return CF_ERR("Invalid VulkanFrameSyncMode");
}

Result<bool> ResolveUseGpuImageConversion(VulkanImageConversionMode mode,
                                          bool supported,
                                          uint64_t staging_bytes,
                                          uint32_t max_storage_buffer_range) {
  const bool fits_storage_buffer =
      staging_bytes <= static_cast<uint64_t>(max_storage_buffer_range);
  switch (mode) {
    case VulkanImageConversionMode::kAuto:
      return supported && fits_storage_buffer;
    case VulkanImageConversionMode::kCpu:
      return false;
    case VulkanImageConversionMode::kGpu:
      CF_EXPECT(bool{supported},
                "GPU image conversion requested, but physical device does not "
                "support R8/R8G8 storage images");
      CF_EXPECT(bool{fits_storage_buffer},
                "GPU image conversion requested, but frame staging buffer ("
                    << staging_bytes
                    << " bytes) exceeds maxStorageBufferRange ("
                    << max_storage_buffer_range << " bytes)");
      return true;
  }
  return CF_ERR("Invalid VulkanImageConversionMode");
}

}  // namespace

bool HasRequiredVideoEncodeExtensions(
    const std::vector<VkExtensionProperties>& extensions) {
  return std::ranges::all_of(
      kRequiredDeviceExtensions, [&extensions](const char* required) -> bool {
        return std::ranges::any_of(
            extensions,
            [required](const VkExtensionProperties& extension) -> bool {
              return strcmp(extension.extensionName, required) == 0;
            });
      });
}

std::optional<uint32_t> FindAv1VideoEncodeQueueFamily(
    const std::vector<VulkanQueueFamilyInfo>& families) {
  const std::vector<VulkanQueueFamilyInfo>::const_iterator it =
      std::ranges::find_if(
          families, [](const VulkanQueueFamilyInfo& family) -> bool {
            return family.properties.queueCount > 0 &&
                   (family.properties.queueFlags &
                    VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0 &&
                   (family.video_codec_operations &
                    VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR) != 0;
          });
  if (it == families.end()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(std::distance(families.begin(), it));
}

std::optional<uint32_t> FindComputeQueueFamily(
    const std::vector<VulkanQueueFamilyInfo>& families) {
  const std::vector<VulkanQueueFamilyInfo>::const_iterator it =
      std::ranges::find_if(
          families, [](const VulkanQueueFamilyInfo& family) -> bool {
            return family.properties.queueCount > 0 &&
                   (family.properties.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
          });
  if (it == families.end()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(std::distance(families.begin(), it));
}

Av1EncodeProfile::Av1EncodeProfile()
    : av1_profile_{
          .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR,
          .pNext = nullptr,
          .stdProfile = STD_VIDEO_AV1_PROFILE_MAIN,
      },
      usage_{
          .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR,
          .pNext = &av1_profile_,
          .videoUsageHints = VK_VIDEO_ENCODE_USAGE_STREAMING_BIT_KHR,
          .videoContentHints = VK_VIDEO_ENCODE_CONTENT_RENDERED_BIT_KHR,
          .tuningMode = VK_VIDEO_ENCODE_TUNING_MODE_LOW_LATENCY_KHR,
      },
      profile_{
          .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
          .pNext = &usage_,
          .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR,
          .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
          .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
          .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
      } {}

void LogVulkanAv1Capabilities(const VulkanAv1Capabilities& capabilities) {
  VLOG(1) << "Vulkan AV1 encode: vendor 0x" << std::hex
          << capabilities.vendor_id << ", rate control modes 0x"
          << capabilities.rate_control_modes << std::dec
          << ", coded picture alignment "
          << capabilities.coded_picture_alignment.width << "x"
          << capabilities.coded_picture_alignment.height << ", max tiles "
          << capabilities.max_tiles.width << "x"
          << capabilities.max_tiles.height << ", superblocks 0x" << std::hex
          << capabilities.superblock_sizes << std::dec << ", max level "
          << capabilities.max_level << ", "
          << capabilities.max_active_reference_pictures
          << " active reference(s), max bitrate "
          << capabilities.max_bitrate_bps << ", single reference name mask 0x"
          << std::hex << capabilities.single_reference_name_mask << std::dec
          << ", max quality level " << capabilities.max_quality_levels
          << ", gop remaining frames required "
          << capabilities.requires_gop_remaining_frames
          << ", timeline_semaphore " << capabilities.supports_timeline_semaphore
          << ", gpu_image_conversion "
          << capabilities.supports_gpu_image_conversion
          << ", max_storage_buffer_range "
          << capabilities.max_storage_buffer_range << ", std header "
          << capabilities.std_header_version.extensionName << " version "
          << capabilities.std_header_version.specVersion;
  for (const VulkanVideoFormatSpec& spec : capabilities.input_formats) {
    VLOG(1) << "Vulkan AV1 encode: input format " << spec.format
            << " type=" << spec.image_type << " tiling=" << spec.tiling
            << " usage=0x" << std::hex << spec.usage_flags << " flags=0x"
            << spec.create_flags << std::dec;
  }
  for (const VulkanVideoFormatSpec& spec : capabilities.dpb_formats) {
    VLOG(1) << "Vulkan AV1 encode: DPB format " << spec.format
            << " type=" << spec.image_type << " tiling=" << spec.tiling
            << " usage=0x" << std::hex << spec.usage_flags << " flags=0x"
            << spec.create_flags << std::dec;
  }
}

Result<void> CheckVulkanAv1Capabilities(
    const VulkanAv1Capabilities& capabilities) {
  CF_EXPECT(HasCompatibleNv12Format(capabilities.input_formats,
                                    kVulkanAv1InputImageUsage),
            "Driver does not accept optimal 2D NV12 encode input with "
            "TRANSFER_DST usage");
  CF_EXPECT(HasCompatibleNv12Format(capabilities.dpb_formats,
                                    kVulkanAv1DpbImageUsage),
            "Driver does not accept optimal 2D NV12 reference pictures");

  constexpr VkVideoEncodeAV1SuperblockSizeFlagsKHR kSupportedSuperblocks =
      VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_64_BIT_KHR |
      VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_128_BIT_KHR;
  CF_EXPECT((capabilities.superblock_sizes & kSupportedSuperblocks) != 0,
            "Driver reports no supported AV1 superblock size");

  constexpr VkVideoEncodeFeedbackFlagsKHR kRequiredFeedback =
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR;
  CF_EXPECT_EQ(
      capabilities.supported_encode_feedback_flags & kRequiredFeedback,
      kRequiredFeedback,
      "Driver does not report required bitstream offset/bytes feedback");

  CF_EXPECT_EQ(strcmp(capabilities.std_header_version.extensionName,
                      VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME),
               0,
               "Driver codec header is "
                   << capabilities.std_header_version.extensionName);
  CF_EXPECT_EQ(
      VK_API_VERSION_MAJOR(capabilities.std_header_version.specVersion),
      VK_API_VERSION_MAJOR(VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION),
      "Driver codec header major version is incompatible with the "
      "vendored header");
  CF_EXPECT_GE(capabilities.std_header_version.specVersion,
               VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION,
               "Driver codec header is older than the vendored one");
  return {};
}

VkVideoEncodeRateControlModeFlagBitsKHR SelectRateControlMode(
    VkVideoEncodeRateControlModeFlagsKHR supported) {
  constexpr VkVideoEncodeRateControlModeFlagBitsKHR kPreference[] = {
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR,
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR,
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR,
  };
  for (const VkVideoEncodeRateControlModeFlagBitsKHR mode : kPreference) {
    if ((supported & mode) != 0) {
      return mode;
    }
  }
  return VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR;
}

bool IsPacedRateControlMode(VkVideoEncodeRateControlModeFlagBitsKHR mode) {
  return mode == VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR ||
         mode == VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
}

VkExtent2D AlignedImageExtent(uint32_t width, uint32_t height,
                              VkExtent2D alignment) {
  const uint64_t aligned_width = RoundUpToLcm2(width, alignment.width);
  const uint64_t aligned_height = RoundUpToLcm2(height, alignment.height);
  const uint64_t max_u32 = std::numeric_limits<uint32_t>::max();
  return VkExtent2D{
      .width = static_cast<uint32_t>(std::min(aligned_width, max_u32)),
      .height = static_cast<uint32_t>(std::min(aligned_height, max_u32)),
  };
}

Result<VulkanAv1EncodeConfig> ResolveVulkanAv1EncodeConfig(
    const VulkanAv1Capabilities& capabilities, uint32_t width, uint32_t height,
    const VulkanAv1EncodeOptions& options) {
  CF_EXPECT_GT(width, 0u, "Invalid frame width");
  CF_EXPECT_GT(height, 0u, "Invalid frame height");
  CF_EXPECT_GT(options.in_flight_slots, 0u, "in_flight_slots must be positive");
  CF_EXPECT_LE(options.in_flight_slots, kMaxInFlightSlots,
               "in_flight_slots exceeds limit");

  const ResolvedExtents extents =
      CF_EXPECT(ResolveExtents(capabilities, width, height));
  const VkExtent2D coded_extent = extents.coded_extent;
  const VkExtent2D image_extent = extents.image_extent;
  CF_EXPECT_LE(capabilities.min_q_index, capabilities.max_q_index,
               "Driver reports an empty qindex range");
  CF_EXPECT_LE(capabilities.max_q_index, kMaxAv1QIndex,
               "Driver reports out-of-range AV1 qindex");

  const uint32_t dpb_slots = std::min(kDpbSlots, capabilities.max_dpb_slots);
  CF_EXPECT_GT(dpb_slots, 0u, "Driver reports no DPB slots");

  const bool use_128x128_superblock =
      CF_EXPECT(SelectSuperblockSize(capabilities.superblock_sizes));
  const StdVideoAV1Level level =
      CF_EXPECT(SelectAv1Level(coded_extent, capabilities.max_level));
  const TileLayout tiles = CF_EXPECT(SelectTileLayout(
      coded_extent, use_128x128_superblock, capabilities.max_tiles));

  const VkVideoEncodeRateControlModeFlagBitsKHR rate_control_mode =
      SelectRateControlMode(capabilities.rate_control_modes);
  CF_EXPECT(
      capabilities.max_rate_control_layers > 0 ||
          rate_control_mode ==
              VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR ||
          rate_control_mode == VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR,
      "Driver reports paced rate control with zero layers");
  if (IsPacedRateControlMode(rate_control_mode)) {
    CF_EXPECT_GT(
        options.virtual_buffer_size_ms, 0u,
        "virtual_buffer_size_ms must be positive for paced rate control");
  }

  const bool use_timeline_semaphore = CF_EXPECT(ResolveUseTimelineSemaphore(
      options.sync_mode, capabilities.supports_timeline_semaphore));
  const uint64_t staging_bytes =
      static_cast<uint64_t>(width) * height * kRgbaBytesPerPixel;
  const bool use_gpu_image_conversion = CF_EXPECT(ResolveUseGpuImageConversion(
      options.image_conversion_mode, capabilities.supports_gpu_image_conversion,
      staging_bytes, capabilities.max_storage_buffer_range));

  const bool inter_frames_supported =
      dpb_slots >= kDpbSlots &&
      capabilities.max_active_reference_pictures >= 1 &&
      capabilities.max_single_reference_count >= 1 &&
      (capabilities.single_reference_name_mask & kLastFrameNameBit) != 0;
  const bool anchor_dpb_on_keyframe =
      inter_frames_supported && capabilities.vendor_id == kNvidiaVendorId;

  const uint32_t max_quality_level = capabilities.max_quality_levels > 0
                                         ? capabilities.max_quality_levels - 1
                                         : 0;
  const uint32_t vbv_initial_ms = std::min(
      options.initial_virtual_buffer_size_ms, options.virtual_buffer_size_ms);

  return VulkanAv1EncodeConfig{
      .width = width,
      .height = height,
      .coded_extent = coded_extent,
      .image_extent = image_extent,
      .q_index = std::clamp(kDefaultQIndex, capabilities.min_q_index,
                            capabilities.max_q_index),
      .dpb_slots = dpb_slots,
      .inter_frames_supported = inter_frames_supported,
      .anchor_dpb_on_keyframe = anchor_dpb_on_keyframe,
      .use_128x128_superblock = use_128x128_superblock,
      .level = level,
      .tile_cols = tiles.cols,
      .tile_rows = tiles.rows,
      .quality_level = std::min(options.quality_level, max_quality_level),
      .in_flight_slots = options.in_flight_slots,
      .use_timeline_semaphore = use_timeline_semaphore,
      .use_gpu_image_conversion = use_gpu_image_conversion,
      .rate_control_mode = rate_control_mode,
      .max_bitrate_bps = capabilities.max_bitrate_bps,
      .min_q_index = capabilities.min_q_index,
      .max_q_index = capabilities.max_q_index,
      .vbv_buffer_size_ms = options.virtual_buffer_size_ms,
      .vbv_initial_size_ms = vbv_initial_ms,
  };
}

}  // namespace cuttlefish
