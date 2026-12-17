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
#include <string.h>

#include <array>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "libyuv/convert_from_argb.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_resources.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr size_t kRgbaBytesPerPixel = 4;

// The encode input format (G8_B8R8_2PLANE_420_UNORM) rarely supports storage
// image usage directly, so the compute shader writes single-plane R8/R8G8
// storage images and copies them into plane 0 and plane 1 of the encode input.
constexpr vk::Format kNv12LumaFormat = vk::Format::eR8Unorm;
constexpr vk::Format kNv12ChromaFormat = vk::Format::eR8G8Unorm;
constexpr vk::ImageUsageFlags kNv12PlaneImageUsage =
    vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc;

// Side of the square workgroup declared by rgba_to_nv12.comp, in 2x2 blocks.
constexpr uint32_t kNv12WorkgroupSize = 8;

constexpr uint32_t kSourceBinding = 0;
constexpr uint32_t kLumaBinding = 1;
constexpr uint32_t kChromaBinding = 2;

// Push-constant block matching `rgba_to_nv12.comp` field-for-field.
struct Nv12ConvertParams {
  uint32_t visible_width = 0;
  uint32_t visible_height = 0;
  uint32_t coded_width = 0;
  uint32_t coded_height = 0;
  uint32_t source_stride_pixels = 0;
  uint32_t red_offset = 0;
};

static_assert(offsetof(Nv12ConvertParams, visible_width) == 0);
static_assert(offsetof(Nv12ConvertParams, visible_height) == 4);
static_assert(offsetof(Nv12ConvertParams, coded_width) == 8);
static_assert(offsetof(Nv12ConvertParams, coded_height) == 12);
static_assert(offsetof(Nv12ConvertParams, source_stride_pixels) == 16);
static_assert(offsetof(Nv12ConvertParams, red_offset) == 20);
static_assert(sizeof(Nv12ConvertParams) == 24);

namespace scopes {
constexpr VkSyncScope kNothing{
    .stage = vk::PipelineStageFlagBits2::eNone,
    .access = vk::AccessFlagBits2::eNone,
};
constexpr VkSyncScope kComputeWrite{
    .stage = vk::PipelineStageFlagBits2::eComputeShader,
    .access = vk::AccessFlagBits2::eShaderStorageWrite,
};
constexpr VkSyncScope kCopyRead{
    .stage = vk::PipelineStageFlagBits2::eCopy,
    .access = vk::AccessFlagBits2::eTransferRead,
};
constexpr VkSyncScope kCopyWrite{
    .stage = vk::PipelineStageFlagBits2::eCopy,
    .access = vk::AccessFlagBits2::eTransferWrite,
};
}  // namespace scopes

uint64_t Nv12FrameSize(VkExtent2D extent) {
  return static_cast<uint64_t>(extent.width) * extent.height * 3 / 2;
}

// Maps a supported 32-bit DRM fourcc pixel format to libyuv's BT.709
// limited-range conversion matrix. libyuv names 32-bit formats in
// little-endian word order: ABGR has R at byte 0 ([R,G,B,A] in memory) and
// ARGB has R at byte 2 ([B,G,R,A]).
Result<const libyuv::ArgbConstants*> Bt709MatrixForDrmFormat(
    uint32_t drm_format) {
  switch (drm_format) {
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_XBGR8888:
      return &libyuv::kAbgrH709Constants;
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
      return &libyuv::kArgbH709Constants;
    default:
      return CF_ERRF("Unsupported DRM pixel format: {:#x}", drm_format);
  }
}

// Converts a packed 4-byte RGBA/BGRA frame to BT.709 limited-range NV12 using
// libyuv, replicating the visible right/bottom edge across any alignment
// padding added for `coded_extent`.
Result<void> ConvertRgbaToNv12Cpu(const Nv12SourceFrame& source,
                                  VkExtent2D coded_extent,
                                  std::span<uint8_t> destination) {
  const size_t visible_width = source.visible_width;
  const size_t visible_height = source.visible_height;
  const size_t coded_width = coded_extent.width;
  const size_t coded_height = coded_extent.height;

  CF_EXPECT_NE(source.pixels.data(), nullptr, "Source pixel buffer is null");
  CF_EXPECT_NE(destination.data(), nullptr, "Destination NV12 buffer is null");
  CF_EXPECT_GT(visible_width, 0u, "Visible width must be positive");
  CF_EXPECT_GT(visible_height, 0u, "Visible height must be positive");
  CF_EXPECT_GE(coded_width, visible_width,
               "Coded width must cover visible width");
  CF_EXPECT_GE(coded_height, visible_height,
               "Coded height must cover visible height");
  CF_EXPECT_EQ(coded_width % 2, 0u, "Coded width must be even");
  CF_EXPECT_EQ(coded_height % 2, 0u, "Coded height must be even");
  CF_EXPECT_GE(source.source_stride_pixels, source.visible_width,
               "Source stride must cover visible width");
  const libyuv::ArgbConstants* const constants =
      CF_EXPECT(Bt709MatrixForDrmFormat(source.drm_format));

  const size_t source_stride_bytes =
      static_cast<size_t>(source.source_stride_pixels) * kRgbaBytesPerPixel;
  const size_t max_int = static_cast<size_t>(std::numeric_limits<int>::max());
  CF_EXPECT_LE(source_stride_bytes, max_int, "Source stride exceeds int range");
  CF_EXPECT_LE(coded_width, max_int, "Coded width exceeds int range");
  CF_EXPECT_LE(coded_height, max_int, "Coded height exceeds int range");

  const size_t min_source_bytes = (visible_height - 1) * source_stride_bytes +
                                  visible_width * kRgbaBytesPerPixel;
  CF_EXPECT_GE(source.pixels.size(), min_source_bytes,
               "Source buffer too small for frame geometry");

  const size_t required_dst = coded_width * coded_height * 3 / 2;
  CF_EXPECT_GE(destination.size(), required_dst,
               "Destination buffer too small for NV12 frame");

  uint8_t* const dst_y = destination.data();
  uint8_t* const dst_uv = dst_y + coded_width * coded_height;
  CF_EXPECT_EQ(
      libyuv::ARGBToNV12Matrix(
          source.pixels.data(), static_cast<int>(source_stride_bytes), dst_y,
          static_cast<int>(coded_width), dst_uv, static_cast<int>(coded_width),
          constants, static_cast<int>(visible_width),
          static_cast<int>(visible_height)),
      0, "libyuv::ARGBToNV12Matrix failed");

  // Replicate edge samples across alignment padding so the encoder sees flat
  // borders instead of stale/zero padding pixels.
  if (coded_width > visible_width) {
    const size_t pad_cols = coded_width - visible_width;
    for (size_t y = 0; y < visible_height; y++) {
      uint8_t* const row = dst_y + y * coded_width;
      memset(row + visible_width, row[visible_width - 1], pad_cols);
    }
  }
  if (coded_height > visible_height) {
    const uint8_t* const last_y_row =
        dst_y + (visible_height - 1) * coded_width;
    for (size_t y = visible_height; y < coded_height; y++) {
      memcpy(dst_y + y * coded_width, last_y_row, coded_width);
    }
  }

  const size_t visible_uv_rows = (visible_height + 1) / 2;
  const size_t visible_uv_bytes = ((visible_width + 1) / 2) * 2;
  if (coded_width > visible_uv_bytes) {
    for (size_t cy = 0; cy < visible_uv_rows; cy++) {
      uint8_t* const uv_row = dst_uv + cy * coded_width;
      const uint8_t u = uv_row[visible_uv_bytes - 2];
      const uint8_t v = uv_row[visible_uv_bytes - 1];
      for (size_t x = visible_uv_bytes; x < coded_width; x += 2) {
        uv_row[x] = u;
        uv_row[x + 1] = v;
      }
    }
  }
  const size_t coded_uv_rows = coded_height / 2;
  if (coded_uv_rows > visible_uv_rows) {
    const uint8_t* const last_uv_row =
        dst_uv + (visible_uv_rows - 1) * coded_width;
    for (size_t cy = visible_uv_rows; cy < coded_uv_rows; cy++) {
      memcpy(dst_uv + cy * coded_width, last_uv_row, coded_width);
    }
  }
  return {};
}

// The two planes of an NV12 frame of `coded_extent` as they lie in a buffer,
// luma first and interleaved chroma after it, each tightly packed.
std::array<vk::BufferImageCopy, 2> Nv12PlaneCopyRegions(
    VkExtent2D coded_extent) {
  return {
      vk::BufferImageCopy{
          .bufferOffset = 0,
          .bufferRowLength = 0,
          .bufferImageHeight = 0,
          .imageSubresource =
              {
                  .aspectMask = vk::ImageAspectFlagBits::ePlane0,
                  .mipLevel = 0,
                  .baseArrayLayer = 0,
                  .layerCount = 1,
              },
          .imageOffset = {0, 0, 0},
          .imageExtent = {coded_extent.width, coded_extent.height, 1},
      },
      vk::BufferImageCopy{
          .bufferOffset = static_cast<vk::DeviceSize>(coded_extent.width) *
                          coded_extent.height,
          .bufferRowLength = 0,
          .bufferImageHeight = 0,
          .imageSubresource =
              {
                  .aspectMask = vk::ImageAspectFlagBits::ePlane1,
                  .mipLevel = 0,
                  .baseArrayLayer = 0,
                  .layerCount = 1,
              },
          .imageOffset = {0, 0, 0},
          .imageExtent = {coded_extent.width / 2, coded_extent.height / 2, 1},
      },
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::ShaderModule>
CreateShaderModule(const VulkanVideoDevice& device, const VkObjectPath& path) {
  // Included at function scope to avoid a namespace-scope non-trivial
  // std::vector destructor and to free the temporary SPIR-V bytes once the
  // compute pipeline has been created.
#include "cuttlefish/host/libs/gpu/shaders/rgba_to_nv12.comp.inl"

  CF_EXPECT(!kRgbaToNv12Comp.empty(), "Embedded NV12 SPIR-V shader is empty");
  CF_EXPECT_EQ(kRgbaToNv12Comp.size() % sizeof(uint32_t), 0u,
               "Embedded NV12 SPIR-V shader size is not a multiple of 4 bytes");
  const vk::ShaderModuleCreateInfo shader_info{
      .codeSize = kRgbaToNv12Comp.size(),
      .pCode = reinterpret_cast<const uint32_t*>(kRgbaToNv12Comp.data()),
  };
  return device.Named(device.device().createShaderModule(shader_info),
                      "vkCreateShaderModule", path);
}

constexpr vk::DescriptorSetLayoutBinding ComputeBinding(
    uint32_t binding, vk::DescriptorType type) {
  return vk::DescriptorSetLayoutBinding{
      .binding = binding,
      .descriptorType = type,
      .descriptorCount = 1,
      .stageFlags = vk::ShaderStageFlagBits::eCompute,
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::DescriptorSetLayout>
CreateDescriptorSetLayout(const VulkanVideoDevice& device,
                          const VkObjectPath& path) {
  const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {
      ComputeBinding(kSourceBinding, vk::DescriptorType::eStorageBuffer),
      ComputeBinding(kLumaBinding, vk::DescriptorType::eStorageImage),
      ComputeBinding(kChromaBinding, vk::DescriptorType::eStorageImage),
  };
  const vk::DescriptorSetLayoutCreateInfo layout_info{
      .bindingCount = static_cast<uint32_t>(bindings.size()),
      .pBindings = bindings.data(),
  };
  return device.Named(device.device().createDescriptorSetLayout(layout_info),
                      "vkCreateDescriptorSetLayout", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::PipelineLayout>
CreatePipelineLayout(const VulkanVideoDevice& device,
                     vk::DescriptorSetLayout set_layout,
                     const VkObjectPath& path) {
  const vk::PushConstantRange push_constants{
      .stageFlags = vk::ShaderStageFlagBits::eCompute,
      .offset = 0,
      .size = sizeof(Nv12ConvertParams),
  };
  const vk::PipelineLayoutCreateInfo layout_info{
      .setLayoutCount = 1,
      .pSetLayouts = &set_layout,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &push_constants,
  };
  return device.Named(device.device().createPipelineLayout(layout_info),
                      "vkCreatePipelineLayout", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::Pipeline> CreateComputePipeline(
    const VulkanVideoDevice& device, vk::ShaderModule shader,
    vk::PipelineLayout layout, const VkObjectPath& path) {
  const vk::ComputePipelineCreateInfo pipeline_info{
      .stage =
          {
              .stage = vk::ShaderStageFlagBits::eCompute,
              .module = shader,
              .pName = "main",
          },
      .layout = layout,
  };
  return device.Named(
      device.device().createComputePipeline(nullptr, pipeline_info),
      "vkCreateComputePipelines", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::DescriptorPool>
CreateSingleSetDescriptorPool(const VulkanVideoDevice& device,
                              const VkObjectPath& path) {
  const std::array<vk::DescriptorPoolSize, 2> sizes = {
      vk::DescriptorPoolSize{
          .type = vk::DescriptorType::eStorageBuffer,
          .descriptorCount = 1,
      },
      vk::DescriptorPoolSize{
          .type = vk::DescriptorType::eStorageImage,
          .descriptorCount = 2,
      },
  };
  const vk::DescriptorPoolCreateInfo pool_info{
      .flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
      .maxSets = 1,
      .poolSizeCount = static_cast<uint32_t>(sizes.size()),
      .pPoolSizes = sizes.data(),
  };
  return device.Named(device.device().createDescriptorPool(pool_info),
                      "vkCreateDescriptorPool", path);
}

Result<VulkanImage> CreatePlaneImage(
    const std::shared_ptr<VulkanVideoDevice>& device, vk::Format format,
    VkExtent2D extent, const VkObjectPath& path) {
  const uint32_t queue_family = device->compute_queue_family();
  const vk::ImageCreateInfo image_info{
      .imageType = vk::ImageType::e2D,
      .format = format,
      .extent = {extent.width, extent.height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eOptimal,
      .usage = kNv12PlaneImageUsage,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  return VulkanImage::Create(device, image_info, vk::ImageViewType::e2D, 1,
                             path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void UpdateLoaderDescriptors(
    const VulkanVideoDevice& device, vk::DescriptorSet descriptor_set,
    vk::Buffer staging_buffer, vk::DeviceSize staging_size,
    vk::ImageView luma_view, vk::ImageView chroma_view) {
  const vk::DescriptorBufferInfo buffer_info{
      .buffer = staging_buffer,
      .offset = 0,
      .range = staging_size,
  };
  const vk::DescriptorImageInfo luma_info{
      .imageView = luma_view,
      .imageLayout = vk::ImageLayout::eGeneral,
  };
  const vk::DescriptorImageInfo chroma_info{
      .imageView = chroma_view,
      .imageLayout = vk::ImageLayout::eGeneral,
  };
  const std::array<vk::WriteDescriptorSet, 3> writes = {
      vk::WriteDescriptorSet{
          .dstSet = descriptor_set,
          .dstBinding = kSourceBinding,
          .descriptorCount = 1,
          .descriptorType = vk::DescriptorType::eStorageBuffer,
          .pBufferInfo = &buffer_info,
      },
      vk::WriteDescriptorSet{
          .dstSet = descriptor_set,
          .dstBinding = kLumaBinding,
          .descriptorCount = 1,
          .descriptorType = vk::DescriptorType::eStorageImage,
          .pImageInfo = &luma_info,
      },
      vk::WriteDescriptorSet{
          .dstSet = descriptor_set,
          .dstBinding = kChromaBinding,
          .descriptorCount = 1,
          .descriptorType = vk::DescriptorType::eStorageImage,
          .pImageInfo = &chroma_info,
      },
  };
  device.device().updateDescriptorSets(writes, {});
}

}  // namespace

VkExtent2D Nv12DispatchGroupCount(uint32_t coded_width, uint32_t coded_height) {
  const uint32_t blocks_x = (coded_width + 1) / 2;
  const uint32_t blocks_y = (coded_height + 1) / 2;
  return VkExtent2D{
      .width = (blocks_x + kNv12WorkgroupSize - 1) / kNv12WorkgroupSize,
      .height = (blocks_y + kNv12WorkgroupSize - 1) / kNv12WorkgroupSize,
  };
}

Result<uint32_t> DrmFormatRedOffset(uint32_t drm_format) {
  switch (drm_format) {
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_XBGR8888:
      return 0u;
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
      return 2u;
    default:
      return CF_ERRF("Unsupported DRM pixel format: {:#x}", drm_format);
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI
Result<std::shared_ptr<const VulkanNv12ComputePipeline>>
VulkanNv12ComputePipeline::Create(std::shared_ptr<VulkanVideoDevice> device,
                                  const VkObjectPath& path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  const vk::raii::ShaderModule shader =
      CF_EXPECT(CreateShaderModule(*device, path / "shader"));
  vk::raii::DescriptorSetLayout descriptor_set_layout = CF_EXPECT(
      CreateDescriptorSetLayout(*device, path / "descriptor_set_layout"));
  vk::raii::PipelineLayout pipeline_layout = CF_EXPECT(CreatePipelineLayout(
      *device, *descriptor_set_layout, path / "pipeline_layout"));
  vk::raii::Pipeline pipeline = CF_EXPECT(CreateComputePipeline(
      *device, *shader, *pipeline_layout, path / "pipeline"));

  return std::shared_ptr<const VulkanNv12ComputePipeline>(
      new VulkanNv12ComputePipeline(
          std::move(device), std::move(descriptor_set_layout),
          std::move(pipeline_layout), std::move(pipeline)));
}

VulkanNv12ComputePipeline::VulkanNv12ComputePipeline(
    std::shared_ptr<VulkanVideoDevice> device,
    vk::raii::DescriptorSetLayout descriptor_set_layout,
    vk::raii::PipelineLayout pipeline_layout, vk::raii::Pipeline pipeline)
    : device_(std::move(device)),
      descriptor_set_layout_(std::move(descriptor_set_layout)),
      pipeline_layout_(std::move(pipeline_layout)),
      pipeline_(std::move(pipeline)) {}

Result<VulkanNv12ImageCpuLoader> VulkanNv12ImageCpuLoader::Create(
    std::shared_ptr<VulkanVideoDevice> device, VkExtent2D coded_extent,
    const VkObjectPath& path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  CF_EXPECT_GT(coded_extent.width, 0u, "Coded width must be positive");
  CF_EXPECT_GT(coded_extent.height, 0u, "Coded height must be positive");
  CF_EXPECT_EQ(coded_extent.width % 2, 0u, "Coded width must be even");
  CF_EXPECT_EQ(coded_extent.height % 2, 0u, "Coded height must be even");

  const uint32_t queue_family = device->compute_queue_family();
  const vk::DeviceSize nv12_size = Nv12FrameSize(coded_extent);
  const vk::BufferCreateInfo buffer_info{
      .size = nv12_size,
      .usage = vk::BufferUsageFlagBits::eTransferSrc,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
  };
  MappedVulkanBuffer staging = CF_EXPECT(MappedVulkanBuffer::Create(
      std::move(device), buffer_info, VulkanHostAccess::kUploadWriteCombined,
      path / "staging"));
  return VulkanNv12ImageCpuLoader(coded_extent, std::move(staging),
                                  std::vector<uint8_t>(nv12_size));
}

VulkanNv12ImageCpuLoader::VulkanNv12ImageCpuLoader(
    VkExtent2D coded_extent, MappedVulkanBuffer staging,
    std::vector<uint8_t> nv12_scratch)
    : coded_extent_(coded_extent),
      staging_(std::move(staging)),
      nv12_scratch_(std::move(nv12_scratch)) {}

Result<void> VulkanNv12ImageCpuLoader::Stage(const Nv12SourceFrame& source) {
  CF_EXPECT(ConvertRgbaToNv12Cpu(source, coded_extent_, nv12_scratch_));
  return staging_.WriteAndFlush(nv12_scratch_);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanNv12ImageCpuLoader::RecordLoad(const vk::raii::CommandBuffer& cmd,
                                     const VulkanImage& dst_nv12) const {
  // The caller acquires this loader only after its prior GPU work has
  // completed on the host, and every texel is overwritten, so discard prior
  // contents.
  dst_nv12.RecordTransition(cmd, vk::ImageLayout::eUndefined,
                            vk::ImageLayout::eTransferDstOptimal,
                            scopes::kNothing, scopes::kCopyWrite);
  const std::array<vk::BufferImageCopy, 2> regions =
      Nv12PlaneCopyRegions(coded_extent_);
  cmd.copyBufferToImage(staging_.buffer(), dst_nv12.image(),
                        vk::ImageLayout::eTransferDstOptimal, regions);
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VulkanNv12ImageGpuLoader>
VulkanNv12ImageGpuLoader::Create(
    std::shared_ptr<VulkanVideoDevice> device,
    std::shared_ptr<const VulkanNv12ComputePipeline> pipeline,
    VkExtent2D visible_extent, VkExtent2D coded_extent,
    const VkObjectPath& path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  CF_EXPECT_NE(pipeline, nullptr, "VulkanNv12ComputePipeline must not be null");
  CF_EXPECT_GT(visible_extent.width, 0u, "Visible width must be positive");
  CF_EXPECT_GT(visible_extent.height, 0u, "Visible height must be positive");
  CF_EXPECT_GE(coded_extent.width, visible_extent.width,
               "Coded width must cover visible width");
  CF_EXPECT_GE(coded_extent.height, visible_extent.height,
               "Coded height must cover visible height");
  CF_EXPECT_EQ(coded_extent.width % 2, 0u, "Coded width must be even");
  CF_EXPECT_EQ(coded_extent.height % 2, 0u, "Coded height must be even");

  const vk::DeviceSize staging_size =
      static_cast<vk::DeviceSize>(visible_extent.width) *
      visible_extent.height * kRgbaBytesPerPixel;
  CF_EXPECT_LE(staging_size, device->max_storage_buffer_range(),
               path.str() << ": staging buffer exceeds maxStorageBufferRange");

  const uint32_t queue_family = device->compute_queue_family();
  const vk::BufferCreateInfo staging_info{
      .size = staging_size,
      .usage = vk::BufferUsageFlagBits::eStorageBuffer,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
  };
  MappedVulkanBuffer staging = CF_EXPECT(MappedVulkanBuffer::Create(
      device, staging_info, VulkanHostAccess::kUploadWriteCombined,
      path / "staging"));

  const VkExtent2D chroma_extent = {
      .width = coded_extent.width / 2,
      .height = coded_extent.height / 2,
  };
  VulkanImage luma = CF_EXPECT(CreatePlaneImage(
      device, kNv12LumaFormat, coded_extent, path / "nv12_luma"));
  VulkanImage chroma = CF_EXPECT(CreatePlaneImage(
      device, kNv12ChromaFormat, chroma_extent, path / "nv12_chroma"));

  vk::raii::DescriptorPool descriptor_pool = CF_EXPECT(
      CreateSingleSetDescriptorPool(*device, path / "nv12_desc_pool"));

  const vk::DescriptorSetLayout set_layout = pipeline->descriptor_set_layout();
  const vk::DescriptorSetAllocateInfo alloc_info{
      .descriptorPool = *descriptor_pool,
      .descriptorSetCount = 1,
      .pSetLayouts = &set_layout,
  };
  std::vector<vk::raii::DescriptorSet> sets =
      CF_EXPECTF(VkExpect(device->device().allocateDescriptorSets(alloc_info),
                          "vkAllocateDescriptorSets"),
                 "{}", path.str());
  CF_EXPECT_EQ(sets.size(), 1u,
               path.str() << ": expected one allocated descriptor set");
  device->SetName(*sets[0], (path / "nv12_desc_set").str());

  UpdateLoaderDescriptors(*device, *sets[0], staging.buffer(), staging.size(),
                          luma.view(), chroma.view());

  return VulkanNv12ImageGpuLoader(
      std::move(device), std::move(pipeline), visible_extent, coded_extent,
      std::move(staging), std::move(luma), std::move(chroma),
      std::move(descriptor_pool), std::move(sets[0]));
}

VulkanNv12ImageGpuLoader::VulkanNv12ImageGpuLoader(
    std::shared_ptr<VulkanVideoDevice> device,
    std::shared_ptr<const VulkanNv12ComputePipeline> pipeline,
    VkExtent2D visible_extent, VkExtent2D coded_extent,
    MappedVulkanBuffer staging, VulkanImage luma, VulkanImage chroma,
    vk::raii::DescriptorPool descriptor_pool,
    vk::raii::DescriptorSet descriptor_set)
    : device_(std::move(device)),
      pipeline_(std::move(pipeline)),
      visible_extent_(visible_extent),
      coded_extent_(coded_extent),
      staging_(std::move(staging)),
      luma_(std::move(luma)),
      chroma_(std::move(chroma)),
      descriptor_pool_(std::move(descriptor_pool)),
      descriptor_set_(std::move(descriptor_set)) {}

Result<void> VulkanNv12ImageGpuLoader::Stage(const Nv12SourceFrame& source) {
  CF_EXPECT_NE(source.pixels.data(), nullptr, "Source pixel buffer is null");
  CF_EXPECT_EQ(source.visible_width, visible_extent_.width,
               "Source width differs from loader visible width");
  CF_EXPECT_EQ(source.visible_height, visible_extent_.height,
               "Source height differs from loader visible height");
  CF_EXPECT_GE(source.source_stride_pixels, source.visible_width,
               "Source stride must cover visible width");
  const uint32_t red_offset = CF_EXPECT(DrmFormatRedOffset(source.drm_format));

  const size_t row_bytes =
      static_cast<size_t>(visible_extent_.width) * kRgbaBytesPerPixel;
  const size_t source_stride_bytes =
      static_cast<size_t>(source.source_stride_pixels) * kRgbaBytesPerPixel;
  const size_t min_source_bytes =
      (static_cast<size_t>(visible_extent_.height) - 1) * source_stride_bytes +
      row_bytes;
  CF_EXPECT_GE(source.pixels.size(), min_source_bytes,
               "Source buffer too small for frame geometry");

  CF_EXPECT(staging_.WriteRowsAndFlush(source.pixels.data(),
                                       source_stride_bytes, row_bytes,
                                       visible_extent_.height));
  pending_red_offset_ = red_offset;
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanNv12ImageGpuLoader::RecordLoad(const vk::raii::CommandBuffer& cmd,
                                     const VulkanImage& dst_nv12) const {
  CF_EXPECT(pending_red_offset_.has_value(),
            "Stage() must be called before RecordLoad()");

  const Nv12ConvertParams params = {
      .visible_width = visible_extent_.width,
      .visible_height = visible_extent_.height,
      .coded_width = coded_extent_.width,
      .coded_height = coded_extent_.height,
      .source_stride_pixels = visible_extent_.width,
      .red_offset = *pending_red_offset_,
  };

  // Every texel of luma_, chroma_, and dst_nv12 is overwritten and the slot is
  // idle on the GPU before recording, so prior contents can be discarded.
  const std::array<vk::ImageMemoryBarrier2, 3> pre_barriers = {
      luma_.TransitionBarrier(vk::ImageLayout::eUndefined,
                              vk::ImageLayout::eGeneral, scopes::kNothing,
                              scopes::kComputeWrite),
      chroma_.TransitionBarrier(vk::ImageLayout::eUndefined,
                                vk::ImageLayout::eGeneral, scopes::kNothing,
                                scopes::kComputeWrite),
      dst_nv12.TransitionBarrier(vk::ImageLayout::eUndefined,
                                 vk::ImageLayout::eTransferDstOptimal,
                                 scopes::kNothing, scopes::kCopyWrite),
  };
  RecordImageBarriers(cmd, pre_barriers);

  cmd.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline_->pipeline());
  cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,
                         pipeline_->pipeline_layout(), 0, {*descriptor_set_},
                         {});
  cmd.pushConstants<Nv12ConvertParams>(pipeline_->pipeline_layout(),
                                       vk::ShaderStageFlagBits::eCompute, 0,
                                       params);

  const VkExtent2D groups =
      Nv12DispatchGroupCount(coded_extent_.width, coded_extent_.height);
  cmd.dispatch(groups.width, groups.height, 1);

  const std::array<vk::ImageMemoryBarrier2, 2> post_compute_barriers = {
      luma_.TransitionBarrier(vk::ImageLayout::eGeneral,
                              vk::ImageLayout::eTransferSrcOptimal,
                              scopes::kComputeWrite, scopes::kCopyRead),
      chroma_.TransitionBarrier(vk::ImageLayout::eGeneral,
                                vk::ImageLayout::eTransferSrcOptimal,
                                scopes::kComputeWrite, scopes::kCopyRead),
  };
  RecordImageBarriers(cmd, post_compute_barriers);

  const vk::ImageCopy luma_copy{
      .srcSubresource =
          {
              .aspectMask = vk::ImageAspectFlagBits::eColor,
              .mipLevel = 0,
              .baseArrayLayer = 0,
              .layerCount = 1,
          },
      .srcOffset = {0, 0, 0},
      .dstSubresource =
          {
              .aspectMask = vk::ImageAspectFlagBits::ePlane0,
              .mipLevel = 0,
              .baseArrayLayer = 0,
              .layerCount = 1,
          },
      .dstOffset = {0, 0, 0},
      .extent = {coded_extent_.width, coded_extent_.height, 1},
  };
  cmd.copyImage(luma_.image(), vk::ImageLayout::eTransferSrcOptimal,
                dst_nv12.image(), vk::ImageLayout::eTransferDstOptimal,
                luma_copy);

  const vk::ImageCopy chroma_copy{
      .srcSubresource =
          {
              .aspectMask = vk::ImageAspectFlagBits::eColor,
              .mipLevel = 0,
              .baseArrayLayer = 0,
              .layerCount = 1,
          },
      .srcOffset = {0, 0, 0},
      .dstSubresource =
          {
              .aspectMask = vk::ImageAspectFlagBits::ePlane1,
              .mipLevel = 0,
              .baseArrayLayer = 0,
              .layerCount = 1,
          },
      .dstOffset = {0, 0, 0},
      .extent = {coded_extent_.width / 2, coded_extent_.height / 2, 1},
  };
  cmd.copyImage(chroma_.image(), vk::ImageLayout::eTransferSrcOptimal,
                dst_nv12.image(), vk::ImageLayout::eTransferDstOptimal,
                chroma_copy);
  return {};
}

}  // namespace cuttlefish
