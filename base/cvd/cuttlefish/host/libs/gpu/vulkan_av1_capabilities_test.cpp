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

#include <stdint.h>
#include <stdio.h>

#include <optional>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "vk_video/vulkan_video_codec_av1std.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vk_video/vulkan_video_codecs_common.h"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

VkExtensionProperties MakeExtension(const char* name) {
  VkExtensionProperties extension = {};
  snprintf(extension.extensionName, sizeof(extension.extensionName), "%s",
           name);
  return extension;
}

VulkanQueueFamilyInfo MakeQueueFamily(
    VkQueueFlags flags, VkVideoCodecOperationFlagsKHR video_ops = 0) {
  return VulkanQueueFamilyInfo{
      .properties =
          VkQueueFamilyProperties{.queueFlags = flags, .queueCount = 1},
      .video_codec_operations = video_ops,
  };
}

VulkanVideoFormatSpec FormatSpec(VkFormat format, VkImageUsageFlags usage) {
  return VulkanVideoFormatSpec{
      .format = format,
      .create_flags = 0,
      .image_type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage_flags = usage,
  };
}

VulkanAv1Capabilities UsableCapabilities() {
  VulkanAv1Capabilities capabilities = {
      .std_header_version =
          {
              .specVersion = VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION,
          },
      .supported_encode_feedback_flags =
          VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
          VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR,
      .superblock_sizes = VK_VIDEO_ENCODE_AV1_SUPERBLOCK_SIZE_64_BIT_KHR,
      .input_formats = {FormatSpec(VK_FORMAT_R8_UNORM,
                                   kVulkanAv1InputImageUsage),
                        FormatSpec(kVulkanAv1EncodeFormat,
                                   kVulkanAv1InputImageUsage)},
      .dpb_formats = {FormatSpec(kVulkanAv1EncodeFormat,
                                 kVulkanAv1DpbImageUsage)},
  };
  snprintf(capabilities.std_header_version.extensionName,
           sizeof(capabilities.std_header_version.extensionName), "%s",
           VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME);
  return capabilities;
}

TEST(Av1EncodeProfileTest, ChainsUsageAndAv1Profile) {
  const Av1EncodeProfile profile;
  const VkVideoProfileInfoKHR& info = profile.info();

  EXPECT_EQ(info.videoCodecOperation,
            VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR);
  EXPECT_EQ(info.chromaSubsampling, VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR);
  EXPECT_EQ(info.lumaBitDepth, VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);

  const VkVideoEncodeUsageInfoKHR* usage =
      static_cast<const VkVideoEncodeUsageInfoKHR*>(info.pNext);
  ASSERT_NE(usage, nullptr);
  EXPECT_EQ(usage->sType, VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR);

  const VkVideoEncodeAV1ProfileInfoKHR* av1_profile =
      static_cast<const VkVideoEncodeAV1ProfileInfoKHR*>(usage->pNext);
  ASSERT_NE(av1_profile, nullptr);
  EXPECT_EQ(av1_profile->sType,
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR);
  EXPECT_EQ(av1_profile->stdProfile, STD_VIDEO_AV1_PROFILE_MAIN);
}

TEST(CheckVulkanAv1CapabilitiesTest, AcceptsNv12AndTheVendoredHeader) {
  EXPECT_THAT(CheckVulkanAv1Capabilities(UsableCapabilities()), IsOk());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsMissingNv12Input) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.input_formats = {
      FormatSpec(VK_FORMAT_R8_UNORM, kVulkanAv1InputImageUsage)};
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsNv12InputWithoutTransferDstUsage) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.input_formats = {FormatSpec(
      kVulkanAv1EncodeFormat, VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR)};
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsLinearOnlyNv12Input) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.input_formats = {VulkanVideoFormatSpec{
      .format = kVulkanAv1EncodeFormat,
      .image_type = VK_IMAGE_TYPE_2D,
      .tiling = VK_IMAGE_TILING_LINEAR,
      .usage_flags = kVulkanAv1InputImageUsage,
  }};
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsMissingNv12References) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.dpb_formats = {};
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsMissingSuperblockSizes) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.superblock_sizes = 0;
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsMissingBitstreamFeedback) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.supported_encode_feedback_flags =
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR;
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsAnotherCodecHeader) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  snprintf(capabilities.std_header_version.extensionName,
           sizeof(capabilities.std_header_version.extensionName), "%s",
           "VK_STD_vulkan_video_codec_h264_encode");
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsAnOlderCodecHeader) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.std_header_version.specVersion =
      VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION - 1;
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(CheckVulkanAv1CapabilitiesTest, RejectsIncompatibleMajorVersion) {
  VulkanAv1Capabilities capabilities = UsableCapabilities();
  capabilities.std_header_version.specVersion = VK_MAKE_VIDEO_STD_VERSION(
      VK_API_VERSION_MAJOR(VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION) +
          1,
      0, 0);
  EXPECT_THAT(CheckVulkanAv1Capabilities(capabilities), IsError());
}

TEST(VulkanQueueSelectionTest, NoEncodeQueueFamilyIsRejected) {
  const std::vector<VulkanQueueFamilyInfo> families = {
      MakeQueueFamily(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT),
      MakeQueueFamily(VK_QUEUE_TRANSFER_BIT),
      MakeQueueFamily(VK_QUEUE_VIDEO_DECODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR),
  };
  EXPECT_EQ(FindAv1VideoEncodeQueueFamily(families), std::nullopt);
}

TEST(VulkanQueueSelectionTest, NonAv1EncodeQueueFamilyIsSkipped) {
  const std::vector<VulkanQueueFamilyInfo> families = {
      MakeQueueFamily(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT),
      MakeQueueFamily(VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR |
                          VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR),
      MakeQueueFamily(VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR),
  };
  EXPECT_EQ(FindAv1VideoEncodeQueueFamily(families),
            std::optional<uint32_t>(2));
}

TEST(VulkanQueueSelectionTest, EncodeQueueWithoutAv1OpIsRejected) {
  const std::vector<VulkanQueueFamilyInfo> families = {
      MakeQueueFamily(VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR),
  };
  EXPECT_EQ(FindAv1VideoEncodeQueueFamily(families), std::nullopt);
}

TEST(VulkanQueueSelectionTest, ComputeQueueFamilyIsSeparateFromEncode) {
  const std::vector<VulkanQueueFamilyInfo> families = {
      MakeQueueFamily(VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT),
      MakeQueueFamily(VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR),
  };
  EXPECT_EQ(FindComputeQueueFamily(families), std::optional<uint32_t>(0));
  EXPECT_EQ(FindAv1VideoEncodeQueueFamily(families),
            std::optional<uint32_t>(1));
}

TEST(VulkanQueueSelectionTest, NoComputeQueueFamilyIsFound) {
  const std::vector<VulkanQueueFamilyInfo> families = {
      MakeQueueFamily(VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
                      VK_VIDEO_CODEC_OPERATION_ENCODE_AV1_BIT_KHR),
  };
  EXPECT_EQ(FindComputeQueueFamily(families), std::nullopt);
}

TEST(VulkanQueueSelectionTest, MissingAv1ExtensionIsRejected) {
  const std::vector<VkExtensionProperties> extensions = {
      MakeExtension(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME),
      MakeExtension(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME),
  };
  EXPECT_FALSE(HasRequiredVideoEncodeExtensions(extensions));
}

TEST(VulkanQueueSelectionTest, DecodeOnlyDeviceIsRejected) {
  const std::vector<VkExtensionProperties> extensions = {
      MakeExtension(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME),
      MakeExtension(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME),
  };
  EXPECT_FALSE(HasRequiredVideoEncodeExtensions(extensions));
}

TEST(VulkanQueueSelectionTest, NoExtensionsIsRejected) {
  EXPECT_FALSE(HasRequiredVideoEncodeExtensions({}));
}

TEST(VulkanQueueSelectionTest, AllRequiredExtensionsAccepted) {
  const std::vector<VkExtensionProperties> extensions = {
      MakeExtension(VK_KHR_SWAPCHAIN_EXTENSION_NAME),
      MakeExtension(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME),
      MakeExtension(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME),
      MakeExtension(VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME),
  };
  EXPECT_TRUE(HasRequiredVideoEncodeExtensions(extensions));
}

}  // namespace
}  // namespace cuttlefish
