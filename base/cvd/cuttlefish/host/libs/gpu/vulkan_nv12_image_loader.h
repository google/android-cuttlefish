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

#include <memory>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_resources.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Packed 32-bit RGBA/BGRA frame source passed to a VulkanNv12ImageLoader.
struct Nv12SourceFrame {
  std::span<const uint8_t> pixels;
  uint32_t visible_width = 0;
  uint32_t visible_height = 0;
  // Distance between source rows, in pixels.
  uint32_t source_stride_pixels = 0;
  // DRM fourcc pixel format (`DRM_FORMAT_ABGR8888`, `DRM_FORMAT_XBGR8888`,
  // `DRM_FORMAT_ARGB8888`, or `DRM_FORMAT_XRGB8888`).
  uint32_t drm_format = 0;
};

// Returns the compute workgroup count for `coded_width` x `coded_height`.
// Each invocation covers a 2x2 pixel block in an 8x8 workgroup; partial
// workgroups at the right/bottom edges are rounded up and extra invocations
// return early.
VkExtent2D Nv12DispatchGroupCount(uint32_t coded_width, uint32_t coded_height);

// Maps a supported 32-bit DRM fourcc pixel format (`DRM_FORMAT_ABGR8888`,
// `DRM_FORMAT_XBGR8888`, `DRM_FORMAT_ARGB8888`, or `DRM_FORMAT_XRGB8888`) to
// the byte offset of red within each little-endian 4-byte pixel (0 or 2).
Result<uint32_t> DrmFormatRedOffset(uint32_t drm_format);

// Immutable shared compute pipeline for RGBA/BGRA -> NV12 conversion.
// Shared via std::shared_ptr by every VulkanNv12ImageGpuLoader so pipeline
// objects always outlive all loaders that dispatch against them.
class VulkanNv12ComputePipeline {
 public:
  static Result<std::shared_ptr<const VulkanNv12ComputePipeline>> Create(
      std::shared_ptr<VulkanVideoDevice> device, const VkObjectPath& path);

  VulkanNv12ComputePipeline(const VulkanNv12ComputePipeline&) = delete;
  VulkanNv12ComputePipeline& operator=(const VulkanNv12ComputePipeline&) =
      delete;

  vk::DescriptorSetLayout descriptor_set_layout() const {
    return *descriptor_set_layout_;
  }
  vk::PipelineLayout pipeline_layout() const { return *pipeline_layout_; }
  vk::Pipeline pipeline() const { return *pipeline_; }

 private:
  VulkanNv12ComputePipeline(std::shared_ptr<VulkanVideoDevice> device,
                            vk::raii::DescriptorSetLayout descriptor_set_layout,
                            vk::raii::PipelineLayout pipeline_layout,
                            vk::raii::Pipeline pipeline);

  // Strictly top-down declaration order (destroyed bottom-to-top):
  // pipeline_ -> pipeline_layout_ -> descriptor_set_layout_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  vk::raii::DescriptorSetLayout descriptor_set_layout_{nullptr};
  vk::raii::PipelineLayout pipeline_layout_{nullptr};
  vk::raii::Pipeline pipeline_{nullptr};
};

// CPU fallback loader: converts packed RGBA/BGRA to BT.709 limited-range NV12
// on the CPU via libyuv, copies into a host-visible staging buffer, and
// records vkCmdCopyBufferToImage into the encode input.
class VulkanNv12ImageCpuLoader {
 public:
  static Result<VulkanNv12ImageCpuLoader> Create(
      std::shared_ptr<VulkanVideoDevice> device, VkExtent2D coded_extent,
      const VkObjectPath& path);

  VulkanNv12ImageCpuLoader(const VulkanNv12ImageCpuLoader&) = delete;
  VulkanNv12ImageCpuLoader& operator=(const VulkanNv12ImageCpuLoader&) = delete;
  VulkanNv12ImageCpuLoader(VulkanNv12ImageCpuLoader&&) noexcept = default;
  VulkanNv12ImageCpuLoader& operator=(VulkanNv12ImageCpuLoader&&) = delete;

  // Converts `source` to NV12 into host scratch and flushes to staging_.
  Result<void> Stage(const Nv12SourceFrame& source);

  // Transitions `dst_nv12` from UNDEFINED to TRANSFER_DST_OPTIMAL and records
  // plane 0/1 copies from staging_ into `dst_nv12`.
  Result<void> RecordLoad(const vk::raii::CommandBuffer& cmd,
                          const VulkanImage& dst_nv12) const;

 private:
  VulkanNv12ImageCpuLoader(VkExtent2D coded_extent, MappedVulkanBuffer staging,
                           std::vector<uint8_t> nv12_scratch);

  VkExtent2D coded_extent_ = {};
  MappedVulkanBuffer staging_;
  // Host-side cacheable scratch so libyuv writes sequentially into RAM before
  // a single linear memcpy into write-combined staging memory.
  std::vector<uint8_t> nv12_scratch_;
};

// Self-contained GPU compute loader. Owns its staging storage buffer,
// intermediate R8/R8G8 storage images, 1-set descriptor pool, and descriptor
// set in strict top-down order, plus a shared reference to the immutable
// VulkanNv12ComputePipeline. No external buffer, image, or descriptor pool
// handles are cached.
class VulkanNv12ImageGpuLoader {
 public:
  static Result<VulkanNv12ImageGpuLoader> Create(
      std::shared_ptr<VulkanVideoDevice> device,
      std::shared_ptr<const VulkanNv12ComputePipeline> pipeline,
      VkExtent2D visible_extent, VkExtent2D coded_extent,
      const VkObjectPath& path);

  VulkanNv12ImageGpuLoader(const VulkanNv12ImageGpuLoader&) = delete;
  VulkanNv12ImageGpuLoader& operator=(const VulkanNv12ImageGpuLoader&) = delete;
  VulkanNv12ImageGpuLoader(VulkanNv12ImageGpuLoader&&) noexcept = default;
  VulkanNv12ImageGpuLoader& operator=(VulkanNv12ImageGpuLoader&&) = delete;

  // Packs visible RGBA/BGRA rows from `source` into staging_ and records the
  // pixel format for the subsequent RecordLoad() call.
  Result<void> Stage(const Nv12SourceFrame& source);

  // Records pre-barriers, compute dispatch into luma_/chroma_, post-barriers,
  // and plane 0/1 copies into `dst_nv12`, leaving `dst_nv12` in
  // VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL.
  Result<void> RecordLoad(const vk::raii::CommandBuffer& cmd,
                          const VulkanImage& dst_nv12) const;

 private:
  VulkanNv12ImageGpuLoader(
      std::shared_ptr<VulkanVideoDevice> device,
      std::shared_ptr<const VulkanNv12ComputePipeline> pipeline,
      VkExtent2D visible_extent, VkExtent2D coded_extent,
      MappedVulkanBuffer staging, VulkanImage luma, VulkanImage chroma,
      vk::raii::DescriptorPool descriptor_pool,
      vk::raii::DescriptorSet descriptor_set);

  // Strictly top-down declaration order (destroyed bottom-to-top):
  // descriptor_set_ -> descriptor_pool_ -> chroma_ -> luma_ -> staging_ ->
  // pipeline_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  std::shared_ptr<const VulkanNv12ComputePipeline> pipeline_;
  VkExtent2D visible_extent_ = {};
  VkExtent2D coded_extent_ = {};
  MappedVulkanBuffer staging_;
  VulkanImage luma_;
  VulkanImage chroma_;
  vk::raii::DescriptorPool descriptor_pool_{nullptr};
  vk::raii::DescriptorSet descriptor_set_{nullptr};
  std::optional<uint32_t> pending_red_offset_;
};

using VulkanNv12ImageLoader =
    std::variant<VulkanNv12ImageCpuLoader, VulkanNv12ImageGpuLoader>;

}  // namespace cuttlefish
