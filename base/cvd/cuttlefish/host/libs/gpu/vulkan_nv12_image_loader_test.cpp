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

#include "cuttlefish/host/libs/gpu/vulkan_nv12_image_loader.h"

#include <drm/drm_fourcc.h>
#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/attributes.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_encode_session.h"
#include "cuttlefish/host/libs/gpu/vulkan_resources.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

constexpr uint64_t kFenceTimeoutNs = 5'000'000'000;
constexpr size_t kRgbaBytesPerPixel = 4;

struct LoaderTestGeometry {
  uint32_t visible_width = 0;
  uint32_t visible_height = 0;
  uint32_t coded_width = 0;
  uint32_t coded_height = 0;
  uint32_t source_stride_pixels = 0;
};

struct Rgb {
  int r = 0;
  int g = 0;
  int b = 0;
};

Rgb PatternPixel(uint32_t x, uint32_t y) {
  return Rgb{
      .r = static_cast<int>((x * 7 + y * 3) & 0xff),
      .g = static_cast<int>((x * 5 + y * 11 + 40) & 0xff),
      .b = static_cast<int>((x * 13 + y * 2 + 90) & 0xff),
  };
}

uint8_t ExpectedLuma(Rgb rgb) {
  const int y = ((47 * rgb.r + 157 * rgb.g + 16 * rgb.b + 128) >> 8) + 16;
  return static_cast<uint8_t>(std::clamp(y, 0, 255));
}

int ExpectedChromaU(Rgb rgb) {
  return ((-26 * rgb.r - 87 * rgb.g + 113 * rgb.b + 128) >> 8) + 128;
}

int ExpectedChromaV(Rgb rgb) {
  return ((112 * rgb.r - 102 * rgb.g - 10 * rgb.b + 128) >> 8) + 128;
}

Result<std::vector<uint8_t>> MakePatternBuffer(
    const LoaderTestGeometry& geometry, uint32_t drm_format) {
  const uint32_t red_offset = CF_EXPECT(DrmFormatRedOffset(drm_format));
  const uint32_t blue_offset = 2u - red_offset;
  std::vector<uint8_t> pixels(
      static_cast<size_t>(geometry.source_stride_pixels) *
          geometry.visible_height * kRgbaBytesPerPixel,
      0x5au);
  for (uint32_t y = 0; y < geometry.visible_height; y++) {
    for (uint32_t x = 0; x < geometry.visible_width; x++) {
      const Rgb rgb = PatternPixel(x, y);
      const size_t base =
          (static_cast<size_t>(y) * geometry.source_stride_pixels + x) *
          kRgbaBytesPerPixel;
      pixels[base + red_offset] = static_cast<uint8_t>(rgb.r);
      pixels[base + 1] = static_cast<uint8_t>(rgb.g);
      pixels[base + blue_offset] = static_cast<uint8_t>(rgb.b);
      pixels[base + 3] = 0xff;
    }
  }
  return pixels;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::vector<uint8_t>> RunLoaderReadback(
    const std::shared_ptr<VulkanVideoDevice>& device,
    VulkanNv12ImageLoader& image_loader, const LoaderTestGeometry& geometry,
    uint32_t drm_format) {
  const std::vector<uint8_t> source_pixels =
      CF_EXPECT(MakePatternBuffer(geometry, drm_format));
  const Nv12SourceFrame source = {
      .pixels = source_pixels,
      .visible_width = geometry.visible_width,
      .visible_height = geometry.visible_height,
      .source_stride_pixels = geometry.source_stride_pixels,
      .drm_format = drm_format,
  };
  CF_EXPECT(std::visit(
      [&](auto& loader) -> Result<void> { return loader.Stage(source); },
      image_loader));

  const uint32_t compute_family = device->compute_queue_family();
  const VkObjectPath root("cf.nv12_test");
  const size_t nv12_bytes =
      static_cast<size_t>(geometry.coded_width) * geometry.coded_height * 3 / 2;

  const vk::BufferCreateInfo readback_info{
      .size = nv12_bytes,
      .usage = vk::BufferUsageFlagBits::eTransferDst,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &compute_family,
  };
  MappedVulkanBuffer readback = CF_EXPECT(MappedVulkanBuffer::Create(
      device, readback_info, VulkanHostAccess::kReadbackCached,
      root / "readback"));

  const vk::ImageCreateInfo nv12_image_info{
      .imageType = vk::ImageType::e2D,
      .format = static_cast<vk::Format>(kVulkanAv1EncodeFormat),
      .extent = {geometry.coded_width, geometry.coded_height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eOptimal,
      .usage = vk::ImageUsageFlagBits::eTransferDst |
               vk::ImageUsageFlagBits::eTransferSrc,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &compute_family,
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  VulkanImage nv12_image = CF_EXPECT(VulkanImage::Create(
      device, nv12_image_info, vk::ImageViewType::e2D, 1, root / "nv12"));

  VulkanCommandSlot cmd_slot = CF_EXPECT(
      VulkanCommandSlot::Create(device, compute_family, root / "cmd"));
  vk::raii::Semaphore done_sem =
      CF_EXPECT(device->CreateBinarySemaphore(root / "done_sem"));
  vk::raii::Fence done_fence =
      CF_EXPECT(device->CreateFence(root / "done_fence"));

  {
    ScopedCommandRecorder recorder =
        CF_EXPECT(cmd_slot.BeginOneTime("convert"));
    CF_EXPECT(std::visit(
        [&](const auto& loader) -> Result<void> {
          return loader.RecordLoad(recorder.cmd(), nv12_image);
        },
        image_loader));

    nv12_image.RecordTransition(
        recorder.cmd(), vk::ImageLayout::eTransferDstOptimal,
        vk::ImageLayout::eTransferSrcOptimal,
        VkSyncScope{.stage = vk::PipelineStageFlagBits2::eCopy,
                    .access = vk::AccessFlagBits2::eTransferWrite},
        VkSyncScope{.stage = vk::PipelineStageFlagBits2::eCopy,
                    .access = vk::AccessFlagBits2::eTransferRead});

    const std::array<vk::BufferImageCopy, 2> readback_regions = {
        vk::BufferImageCopy{
            .bufferOffset = 0,
            .imageSubresource =
                {
                    .aspectMask = vk::ImageAspectFlagBits::ePlane0,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
            .imageOffset = {0, 0, 0},
            .imageExtent = {geometry.coded_width, geometry.coded_height, 1},
        },
        vk::BufferImageCopy{
            .bufferOffset = static_cast<vk::DeviceSize>(geometry.coded_width) *
                            geometry.coded_height,
            .imageSubresource =
                {
                    .aspectMask = vk::ImageAspectFlagBits::ePlane1,
                    .mipLevel = 0,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
            .imageOffset = {0, 0, 0},
            .imageExtent = {geometry.coded_width / 2, geometry.coded_height / 2,
                            1},
        },
    };
    recorder.cmd().copyImageToBuffer(nv12_image.image(),
                                     vk::ImageLayout::eTransferSrcOptimal,
                                     readback.buffer(), readback_regions);

    readback.RecordBarrier(
        recorder.cmd(),
        VkSyncScope{.stage = vk::PipelineStageFlagBits2::eCopy,
                    .access = vk::AccessFlagBits2::eTransferWrite},
        VkSyncScope{.stage = vk::PipelineStageFlagBits2::eHost,
                    .access = vk::AccessFlagBits2::eHostRead});
    CF_EXPECT(recorder.End());
  }

  CF_EXPECT(
      device->SubmitTransferBinary(cmd_slot.handle(), *done_sem, *done_fence));
  const std::array<vk::Fence, 1> fences = {*done_fence};
  CF_EXPECT(device->WaitFences(fences, kFenceTimeoutNs));

  const std::span<const uint8_t> output =
      CF_EXPECT(readback.InvalidateAndRead(0, nv12_bytes));
  return std::vector<uint8_t>(output.begin(), output.end());
}

void VerifyComputeOutputExact(const LoaderTestGeometry& geometry,
                              std::span<const uint8_t> output) {
  for (uint32_t y = 0; y < geometry.coded_height; y++) {
    for (uint32_t x = 0; x < geometry.coded_width; x++) {
      const uint32_t sx = std::min(x, geometry.visible_width - 1);
      const uint32_t sy = std::min(y, geometry.visible_height - 1);
      const uint8_t expected_y = ExpectedLuma(PatternPixel(sx, sy));
      EXPECT_EQ(output[static_cast<size_t>(y) * geometry.coded_width + x],
                expected_y)
          << "luma mismatch at (" << x << ", " << y << ")";
    }
  }

  const size_t chroma_base =
      static_cast<size_t>(geometry.coded_width) * geometry.coded_height;
  for (uint32_t by = 0; by < geometry.coded_height / 2; by++) {
    for (uint32_t bx = 0; bx < geometry.coded_width / 2; bx++) {
      int u_sum = 0;
      int v_sum = 0;
      for (uint32_t dy = 0; dy < 2; dy++) {
        for (uint32_t dx = 0; dx < 2; dx++) {
          const uint32_t sx = std::min(bx * 2 + dx, geometry.visible_width - 1);
          const uint32_t sy =
              std::min(by * 2 + dy, geometry.visible_height - 1);
          const Rgb rgb = PatternPixel(sx, sy);
          u_sum += ExpectedChromaU(rgb);
          v_sum += ExpectedChromaV(rgb);
        }
      }
      const uint8_t expected_u =
          static_cast<uint8_t>(std::clamp((u_sum + 2) >> 2, 0, 255));
      const uint8_t expected_v =
          static_cast<uint8_t>(std::clamp((v_sum + 2) >> 2, 0, 255));
      const size_t offset =
          chroma_base + static_cast<size_t>(by) * geometry.coded_width + bx * 2;
      EXPECT_EQ(output[offset], expected_u)
          << "chroma U mismatch at block (" << bx << ", " << by << ")";
      EXPECT_EQ(output[offset + 1], expected_v)
          << "chroma V mismatch at block (" << bx << ", " << by << ")";
    }
  }
}

TEST(Nv12DispatchGroupCountTest, CoversEveryBlock) {
  // 1920x1088 is 960x544 blocks of 2x2, which is 120x68 workgroups of 8x8.
  const VkExtent2D groups = Nv12DispatchGroupCount(1920, 1088);
  EXPECT_EQ(groups.width, 120u);
  EXPECT_EQ(groups.height, 68u);
}

TEST(Nv12DispatchGroupCountTest, ExactMultipleAddsNoWorkgroup) {
  // 1280x720 is 640x360 blocks, which is 80 by 45 workgroups exactly.
  const VkExtent2D groups = Nv12DispatchGroupCount(1280, 720);
  EXPECT_EQ(groups.width, 80u);
  EXPECT_EQ(groups.height, 45u);
}

TEST(Nv12DispatchGroupCountTest, RoundsPartialWorkgroupsUp) {
  // 1240x568 is 620x284 blocks, so both dimensions need a partial workgroup.
  const VkExtent2D groups = Nv12DispatchGroupCount(1240, 568);
  EXPECT_EQ(groups.width, 78u);
  EXPECT_EQ(groups.height, 36u);
  EXPECT_GE(groups.width * 8 * 2, 1240u);
  EXPECT_GE(groups.height * 8 * 2, 568u);
}

TEST(DrmFormatRedOffsetTest, MapsSupportedFormatsAndRejectsUnsupported) {
  EXPECT_THAT(DrmFormatRedOffset(DRM_FORMAT_ABGR8888), IsOkAndValue(0u));
  EXPECT_THAT(DrmFormatRedOffset(DRM_FORMAT_XBGR8888), IsOkAndValue(0u));
  EXPECT_THAT(DrmFormatRedOffset(DRM_FORMAT_ARGB8888), IsOkAndValue(2u));
  EXPECT_THAT(DrmFormatRedOffset(DRM_FORMAT_XRGB8888), IsOkAndValue(2u));
  EXPECT_THAT(DrmFormatRedOffset(DRM_FORMAT_RGB565), IsError());
}

void RunGpuAndCpuComparison(const LoaderTestGeometry& geometry) {
  if (!IsVulkanAv1EncodeSupported()) {
    GTEST_SKIP() << "No Vulkan AV1 encode device";
  }
  const Result<std::shared_ptr<VulkanVideoDevice>> device =
      VulkanVideoDevice::Get();
  ASSERT_THAT(device, IsOk());
  if (!(*device)->supports_gpu_image_conversion()) {
    GTEST_SKIP() << "Device does not support GPU NV12 image conversion";
  }

  const VkObjectPath root("cf.nv12_test");
  const Result<std::shared_ptr<const VulkanNv12ComputePipeline>> pipeline =
      VulkanNv12ComputePipeline::Create(*device, root / "nv12");
  ASSERT_THAT(pipeline, IsOk());

  Result<VulkanNv12ImageGpuLoader> gpu_loader_res =
      VulkanNv12ImageGpuLoader::Create(
          *device, *pipeline,
          VkExtent2D{geometry.visible_width, geometry.visible_height},
          VkExtent2D{geometry.coded_width, geometry.coded_height},
          root / "gpu_loader");
  ASSERT_THAT(gpu_loader_res, IsOk());
  VulkanNv12ImageLoader gpu_loader(std::move(*gpu_loader_res));

  Result<VulkanNv12ImageCpuLoader> cpu_loader_res =
      VulkanNv12ImageCpuLoader::Create(
          *device, VkExtent2D{geometry.coded_width, geometry.coded_height},
          root / "cpu_loader");
  ASSERT_THAT(cpu_loader_res, IsOk());
  VulkanNv12ImageLoader cpu_loader(std::move(*cpu_loader_res));

  for (const uint32_t drm_format : {DRM_FORMAT_ABGR8888, DRM_FORMAT_ARGB8888}) {
    const Result<std::vector<uint8_t>> gpu_out =
        RunLoaderReadback(*device, gpu_loader, geometry, drm_format);
    ASSERT_THAT(gpu_out, IsOk());
    VerifyComputeOutputExact(geometry, *gpu_out);

    const Result<std::vector<uint8_t>> cpu_out =
        RunLoaderReadback(*device, cpu_loader, geometry, drm_format);
    ASSERT_THAT(cpu_out, IsOk());
    ASSERT_EQ(cpu_out->size(), gpu_out->size());

    // All luma bytes (including replicated padding) agree between GPU and
    // CPU libyuv paths.
    const size_t luma_bytes =
        static_cast<size_t>(geometry.coded_width) * geometry.coded_height;
    for (size_t i = 0; i < luma_bytes; i++) {
      EXPECT_NEAR((*gpu_out)[i], (*cpu_out)[i], 2)
          << "GPU vs CPU luma divergence at byte " << i << " for format "
          << drm_format;
    }

    // All interior visible chroma blocks agree between GPU and CPU libyuv
    // paths. (Edge/padding chroma blocks differ subtly when the last two
    // visible columns or rows differ: GPU clamps source pixel coordinates to
    // the visible edge before 2x2 subsampling, whereas CPU replicates the last
    // subsampled UV pair.)
    for (uint32_t by = 0; by < geometry.visible_height / 2; by++) {
      for (uint32_t bx = 0; bx < geometry.visible_width / 2; bx++) {
        const size_t offset = luma_bytes +
                              static_cast<size_t>(by) * geometry.coded_width +
                              bx * 2;
        EXPECT_NEAR((*gpu_out)[offset], (*cpu_out)[offset], 2)
            << "GPU vs CPU U divergence at block (" << bx << ", " << by
            << ") for format " << drm_format;
        EXPECT_NEAR((*gpu_out)[offset + 1], (*cpu_out)[offset + 1], 2)
            << "GPU vs CPU V divergence at block (" << bx << ", " << by
            << ") for format " << drm_format;
      }
    }
  }
}

TEST(VulkanNv12ImageLoaderHardwareTest, GpuAndCpuLoadersConvertAbgrAndArgb) {
  RunGpuAndCpuComparison(LoaderTestGeometry{
      .visible_width = 34,
      .visible_height = 22,
      .coded_width = 48,
      .coded_height = 32,
      .source_stride_pixels = 40,
  });
}

TEST(VulkanNv12ImageLoaderHardwareTest, GpuAndCpuLoadersHandleOddDimensions) {
  RunGpuAndCpuComparison(LoaderTestGeometry{
      .visible_width = 35,
      .visible_height = 23,
      .coded_width = 48,
      .coded_height = 32,
      .source_stride_pixels = 40,
  });
}

}  // namespace
}  // namespace cuttlefish
