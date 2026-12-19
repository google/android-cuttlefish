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

#include <optional>
#include <type_traits>
#include <vector>

#include "vk_video/vulkan_video_codec_av1std.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

// The encode input and reference picture format: 8-bit 4:2:0 NV12.
constexpr VkFormat kVulkanAv1EncodeFormat = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

// Required image usage for the encode source image: populated via staging copy
// and consumed by the video encode engine.
constexpr VkImageUsageFlags kVulkanAv1InputImageUsage =
    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR;

// Required image usage for the DPB image.
constexpr VkImageUsageFlags kVulkanAv1DpbImageUsage =
    VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;

// Maximum consecutive inter frames when DPB slot 0 is anchored to the latest
// keyframe. Keeps the keyframe reference fresh and bounds the 8-bit signed AV1
// order_hint relative distance (AV1 §5.9.2) well below 127.
constexpr uint64_t kVulkanAv1MaxAnchoredInterFrames = 60;

// Synchronization primitive mode used by per-slot frame tracking.
enum class VulkanFrameSyncMode {
  // Prefer timeline semaphores when the device exposes them; fall back to
  // binary semaphores + per-queue fences otherwise.
  kAuto,
  // Always use binary semaphores + per-queue fences (no timeline semaphore
  // dependency).
  kBinary,
  // Require timeline semaphores; fail if unsupported by the device.
  kTimeline,
};

// RGBA/BGRA to NV12 image format conversion execution path.
enum class VulkanImageConversionMode {
  // Use the GPU compute shader when the device supports R8/R8G8 storage
  // images; fall back to CPU libyuv conversion otherwise.
  kAuto,
  // Always convert RGBA/BGRA to NV12 on the CPU.
  kCpu,
  // Require GPU compute shader conversion; fail if unsupported by the device.
  kGpu,
};

// Caller-facing tuning options for a Vulkan AV1 encode session. Trivially
// destructible so WebRTC codec configs can embed it in namespace-scope
// constants.
struct VulkanAv1EncodeOptions {
  // Coded picture buffer size and initial fullness in milliseconds of the
  // target bitrate. Must be non-zero for paced rate control modes.
  uint32_t virtual_buffer_size_ms = 200;
  uint32_t initial_virtual_buffer_size_ms = 200;
  // Encode quality level, clamped to the range the driver reports.
  uint32_t quality_level = 3;
  // Per-slot GPU synchronization primitive mode.
  VulkanFrameSyncMode sync_mode = VulkanFrameSyncMode::kAuto;
  // RGBA/BGRA to NV12 image format conversion path.
  VulkanImageConversionMode image_conversion_mode =
      VulkanImageConversionMode::kAuto;
  // Number of rotating in-flight frame slots for pipelined async encoding.
  uint32_t in_flight_slots = 2;
};

static_assert(std::is_trivially_destructible_v<VulkanAv1EncodeOptions>,
              "VulkanAv1EncodeOptions must be trivially destructible");

// A queue family's core properties paired with its supported Vulkan Video
// codec operations from VkQueueFamilyVideoPropertiesKHR.
struct VulkanQueueFamilyInfo {
  VkQueueFamilyProperties properties = {};
  VkVideoCodecOperationFlagsKHR video_codec_operations = 0;
};

// Returns true if `extensions` holds every device extension AV1 encoding needs.
bool HasRequiredVideoEncodeExtensions(
    const std::vector<VkExtensionProperties>& extensions);

// Returns the first queue family that can encode AV1 video (checks both
// VK_QUEUE_VIDEO_ENCODE_BIT_KHR and
// VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR).
std::optional<uint32_t> FindAv1VideoEncodeQueueFamily(
    const std::vector<VulkanQueueFamilyInfo>& families);

// Returns the first queue family with compute support. The staging frame copy
// uses a compute queue because compute queues guarantee (1, 1, 1) image
// transfer granularity, whereas a video encode family need not support
// transfers at all.
std::optional<uint32_t> FindComputeQueueFamily(
    const std::vector<VulkanQueueFamilyInfo>& families);

// The AV1 encode video profile: 8 bit 4:2:0 MAIN, streaming use, low latency
// tuning.
class Av1EncodeProfile {
 public:
  Av1EncodeProfile();

  Av1EncodeProfile(const Av1EncodeProfile&) = delete;
  Av1EncodeProfile& operator=(const Av1EncodeProfile&) = delete;

  const VkVideoProfileInfoKHR& info() const { return profile_; }

 private:
  VkVideoEncodeAV1ProfileInfoKHR av1_profile_;
  VkVideoEncodeUsageInfoKHR usage_;
  VkVideoProfileInfoKHR profile_;
};

// Full VkVideoFormatPropertiesKHR attributes needed to validate and create
// video images in compliance with VUID-VkImageCreateInfo-pNext-06811.
struct VulkanVideoFormatSpec {
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkImageCreateFlags create_flags = 0;
  VkImageType image_type = VK_IMAGE_TYPE_2D;
  VkImageTiling tiling = VK_IMAGE_TILING_OPTIMAL;
  VkImageUsageFlags usage_flags = 0;
};

// The AV1 encode capabilities the encoder branches on, read from the physical
// device and never assumed.
struct VulkanAv1Capabilities {
  uint32_t vendor_id = 0;
  VkDeviceSize min_bitstream_buffer_offset_alignment = 1;
  VkDeviceSize min_bitstream_buffer_size_alignment = 1;
  VkExtent2D min_coded_extent = {};
  VkExtent2D max_coded_extent = {};
  uint32_t max_dpb_slots = 0;
  uint32_t max_active_reference_pictures = 0;
  // The AV1 codec header name and version the driver implements.
  VkExtensionProperties std_header_version = {};

  VkVideoEncodeRateControlModeFlagsKHR rate_control_modes = 0;
  uint32_t max_rate_control_layers = 0;
  // Ceiling for every bitrate handed to the driver.
  uint64_t max_bitrate_bps = 0;
  uint32_t max_quality_levels = 0;
  VkVideoEncodeFeedbackFlagsKHR supported_encode_feedback_flags = 0;

  // AV1 codec-specific capabilities.
  StdVideoAV1Level max_level = STD_VIDEO_AV1_LEVEL_2_0;
  VkExtent2D coded_picture_alignment = {};
  VkExtent2D max_tiles = {1, 1};
  VkVideoEncodeAV1SuperblockSizeFlagsKHR superblock_sizes = 0;
  uint32_t max_single_reference_count = 0;
  uint32_t single_reference_name_mask = 0;
  uint32_t min_q_index = 0;
  uint32_t max_q_index = 0;
  bool requires_gop_remaining_frames = false;

  bool supports_timeline_semaphore = false;
  bool supports_gpu_image_conversion = false;
  uint32_t max_storage_buffer_range = 0;

  std::vector<VulkanVideoFormatSpec> input_formats;
  std::vector<VulkanVideoFormatSpec> dpb_formats;
};

// Logs the queried capabilities at VLOG(1).
void LogVulkanAv1Capabilities(const VulkanAv1Capabilities& capabilities);

// Fails unless the encoder can use a device with these capabilities.
Result<void> CheckVulkanAv1Capabilities(
    const VulkanAv1Capabilities& capabilities);

// Picks the first of CBR, VBR and constant quantizer index that the driver
// reports. The last resort is the driver's own default, which every
// implementation supports.
VkVideoEncodeRateControlModeFlagBitsKHR SelectRateControlMode(
    VkVideoEncodeRateControlModeFlagsKHR supported);

// Returns true for CBR and VBR, the modes that pace against a bitrate.
bool IsPacedRateControlMode(VkVideoEncodeRateControlModeFlagBitsKHR mode);

// Rounds a frame size up to a common multiple of 2 (required for 4:2:0) and
// the alignment the driver reports as codedPictureAlignment to size backing
// NV12 images.
VkExtent2D AlignedImageExtent(uint32_t width, uint32_t height,
                              VkExtent2D alignment);

// Settled encode plan produced by resolving caller options against hardware
// capabilities. Consumed directly by pipeline setup, syntax builders, and
// rate-control chains without intermediate adapter structs.
struct VulkanAv1EncodeConfig {
  uint32_t width = 0;
  uint32_t height = 0;
  // AV1 coded frame extent passed consistently to the sequence header,
  // srcPictureResource, DPB picture resources, tile layout, and level check
  // (satisfying VUID-vkCmdEncodeVideoKHR-flags-10323/10324/10325 without
  // requiring FRAME_SIZE_OVERRIDE_BIT_KHR). Always even for 4:2:0 NV12; equals
  // {width, height} (rounded up to even) whenever AV1's native 8-pixel block
  // rounding already satisfies coded_picture_alignment, and padded to
  // lcm(2, alignment) otherwise (in which case AV1 has no native crop, so
  // receivers/decoders must handle the padded size).
  VkExtent2D coded_extent = {};
  // Padded even extent allocated for backing NV12 input/DPB VkImages, the NV12
  // loader, and VkVideoSessionCreateInfoKHR::maxCodedExtent.
  VkExtent2D image_extent = {};
  uint32_t q_index = 0;
  uint32_t dpb_slots = 0;
  // False where the driver offers no single reference prediction with
  // LAST_FRAME, or fewer than two DPB slots. Every frame is then a key frame.
  bool inter_frames_supported = false;
  // When true, DPB slot 0 stays anchored to the latest keyframe while inter
  // frames reconstruct into slot 1, and consecutive inter frames are bounded
  // by kVulkanAv1MaxAnchoredInterFrames. Works around an NVIDIA Blackwell
  // VK_KHR_video_encode_av1 driver bug where inter-frame DPB reconstructions
  // are written swizzled while reference reads expect unswizzled layout.
  bool anchor_dpb_on_keyframe = false;
  bool use_128x128_superblock = false;
  StdVideoAV1Level level = STD_VIDEO_AV1_LEVEL_2_0;
  uint32_t tile_cols = 1;
  uint32_t tile_rows = 1;
  uint32_t quality_level = 0;
  uint32_t in_flight_slots = 2;
  bool use_timeline_semaphore = false;
  bool use_gpu_image_conversion = false;

  // Settled rate control settings.
  VkVideoEncodeRateControlModeFlagBitsKHR rate_control_mode =
      VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR;
  uint64_t max_bitrate_bps = 0;
  uint32_t min_q_index = 0;
  uint32_t max_q_index = 0;
  uint32_t vbv_buffer_size_ms = 0;
  uint32_t vbv_initial_size_ms = 0;
};

// Fails where the driver cannot encode the requested dimensions/options or
// reports unusable limits.
Result<VulkanAv1EncodeConfig> ResolveVulkanAv1EncodeConfig(
    const VulkanAv1Capabilities& capabilities, uint32_t width, uint32_t height,
    const VulkanAv1EncodeOptions& options);

}  // namespace cuttlefish
