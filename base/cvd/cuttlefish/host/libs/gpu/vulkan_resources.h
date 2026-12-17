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

#include <stddef.h>
#include <stdint.h>

#include <memory>
#include <span>
#include <string_view>

#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Host access pattern used to pick optimal Vulkan memory property preferences.
enum class VulkanHostAccess {
  // CPU writes sequentially, GPU reads: prefer host-coherent write-combined.
  kUploadWriteCombined,
  // GPU writes, CPU reads back: prefer host-cached to avoid slow uncached
  // PCIe BAR reads.
  kReadbackCached,
};

// Named Synchronization2 pipeline stage + access mask pair for readable
// image and buffer barriers.
struct VkSyncScope {
  vk::PipelineStageFlags2 stage = vk::PipelineStageFlagBits2::eNone;
  vk::AccessFlags2 access = vk::AccessFlagBits2::eNone;
};

// Records a single Synchronization2 pipeline barrier holding `barriers`.
void RecordImageBarriers(const vk::raii::CommandBuffer& cmd,
                         std::span<const vk::ImageMemoryBarrier2> barriers);

// Allocates and names device memory for `requirements` using `required` and
// `preferred` memory property flags.
Result<vk::raii::DeviceMemory> AllocateDeviceMemory(
    const VulkanVideoDevice& device, const vk::MemoryRequirements& requirements,
    vk::MemoryPropertyFlags required, vk::MemoryPropertyFlags preferred,
    const VkObjectPath& path);

// Owns a host-visible VkBuffer, its backing VkDeviceMemory, its persistent
// mapping, and a reference to its parent VulkanVideoDevice in strict
// reverse-teardown order (unmap -> destroy buffer -> free memory -> release
// device). All host accesses go through WriteAndFlush / InvalidateAndRead so
// non-coherent flush/invalidate and bounds checks cannot be bypassed.
class MappedVulkanBuffer {
 public:
  static Result<MappedVulkanBuffer> Create(
      std::shared_ptr<VulkanVideoDevice> device,
      const vk::BufferCreateInfo& info, VulkanHostAccess access,
      const VkObjectPath& path);

  ~MappedVulkanBuffer();

  MappedVulkanBuffer(const MappedVulkanBuffer&) = delete;
  MappedVulkanBuffer& operator=(const MappedVulkanBuffer&) = delete;

  MappedVulkanBuffer(MappedVulkanBuffer&& other) noexcept;
  MappedVulkanBuffer& operator=(MappedVulkanBuffer&& other) noexcept;

  vk::Buffer buffer() const { return *buffer_; }
  vk::DeviceSize size() const { return size_; }

  // Copies `data` sequentially into the mapped buffer and flushes if the
  // memory type is not host-coherent.
  Result<void> WriteAndFlush(std::span<const uint8_t> data);

  // Copies `row_count` rows of `row_bytes` (spaced by `src_stride_bytes` in
  // `src`) tightly packed into the mapped buffer and flushes if the memory
  // type is not host-coherent.
  Result<void> WriteRowsAndFlush(const uint8_t* src, size_t src_stride_bytes,
                                 size_t row_bytes, size_t row_count);

  // Invalidates the mapped buffer (if not host-coherent) and returns a
  // bounds-checked read-only view of `[offset, offset + length)`.
  Result<std::span<const uint8_t>> InvalidateAndRead(size_t offset,
                                                     size_t length) const;

  // Records a Synchronization2 buffer memory barrier spanning the full buffer.
  void RecordBarrier(const vk::raii::CommandBuffer& cmd, VkSyncScope src,
                     VkSyncScope dst) const;

 private:
  MappedVulkanBuffer(std::shared_ptr<VulkanVideoDevice> device,
                     vk::raii::DeviceMemory memory, vk::raii::Buffer buffer,
                     uint8_t* mapped, vk::DeviceSize size, bool host_coherent);
  void Unmap();
  Result<void> FlushMapped() const;

  // Destruction order (bottom-to-top after ~MappedVulkanBuffer() calls Unmap):
  // buffer_ -> memory_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  vk::raii::DeviceMemory memory_{nullptr};
  vk::raii::Buffer buffer_{nullptr};
  uint8_t* mapped_ = nullptr;
  vk::DeviceSize size_ = 0;
  bool host_coherent_ = false;
};

// Owns a VkImage, its backing VkDeviceMemory, its single VkImageView spanning
// all `layer_count` layers, and a reference to its parent VulkanVideoDevice.
// Image layout transitions are explicit per-command-buffer contracts rather
// than mutable host-side shadow state so recording/submission failures cannot
// desynchronize host and GPU layout tracking.
class VulkanImage {
 public:
  static Result<VulkanImage> Create(std::shared_ptr<VulkanVideoDevice> device,
                                    const vk::ImageCreateInfo& image_info,
                                    vk::ImageViewType view_type,
                                    uint32_t layer_count,
                                    const VkObjectPath& path);

  VulkanImage(const VulkanImage&) = delete;
  VulkanImage& operator=(const VulkanImage&) = delete;
  VulkanImage(VulkanImage&&) noexcept = default;
  VulkanImage& operator=(VulkanImage&&) = delete;

  vk::Image image() const { return *image_; }
  vk::ImageView view() const { return *view_; }
  uint32_t layer_count() const { return layer_count_; }

  // Builds an image layout transition barrier covering all layers of this
  // image, for batching with RecordImageBarriers().
  vk::ImageMemoryBarrier2 TransitionBarrier(vk::ImageLayout old_layout,
                                            vk::ImageLayout new_layout,
                                            VkSyncScope src,
                                            VkSyncScope dst) const;

  // Records an image layout transition + execution/memory barrier from
  // `old_layout` to `new_layout`.
  void RecordTransition(const vk::raii::CommandBuffer& cmd,
                        vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                        VkSyncScope src, VkSyncScope dst) const;

  // Records an execution/memory barrier preserving `layout`.
  void RecordBarrier(const vk::raii::CommandBuffer& cmd, vk::ImageLayout layout,
                     VkSyncScope src, VkSyncScope dst) const;

 private:
  VulkanImage(std::shared_ptr<VulkanVideoDevice> device,
              vk::raii::DeviceMemory memory, vk::raii::Image image,
              vk::raii::ImageView view, uint32_t layer_count);

  // Destruction order (bottom-to-top): view_ -> image_ -> memory_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  vk::raii::DeviceMemory memory_{nullptr};
  vk::raii::Image image_{nullptr};
  vk::raii::ImageView view_{nullptr};
  uint32_t layer_count_ = 1;
};

// RAII guard for one-time primary command buffer recording, owning any active
// VK_EXT_debug_utils label so the label is always closed strictly before
// vkEndCommandBuffer (including on early-return error paths).
class ScopedCommandRecorder {
 public:
  ScopedCommandRecorder(const vk::raii::CommandBuffer& cmd,
                        bool has_debug_label);
  ~ScopedCommandRecorder();

  ScopedCommandRecorder(const ScopedCommandRecorder&) = delete;
  ScopedCommandRecorder& operator=(const ScopedCommandRecorder&) = delete;
  ScopedCommandRecorder(ScopedCommandRecorder&& other) noexcept;
  ScopedCommandRecorder& operator=(ScopedCommandRecorder&& other) noexcept;

  const vk::raii::CommandBuffer& cmd() const { return *cmd_; }
  Result<void> End();

 private:
  void CloseDebugLabel();

  const vk::raii::CommandBuffer* cmd_ = nullptr;
  bool has_debug_label_ = false;
  bool ended_ = false;
};

// Owns a resettable VkCommandPool, its single primary VkCommandBuffer, and a
// reference to its parent VulkanVideoDevice in safe reverse-teardown order
// (command buffer -> pool -> device).
class VulkanCommandSlot {
 public:
  static Result<VulkanCommandSlot> Create(
      std::shared_ptr<VulkanVideoDevice> device, uint32_t queue_family,
      VkObjectPath path);

  VulkanCommandSlot(const VulkanCommandSlot&) = delete;
  VulkanCommandSlot& operator=(const VulkanCommandSlot&) = delete;
  VulkanCommandSlot(VulkanCommandSlot&&) noexcept = default;
  VulkanCommandSlot& operator=(VulkanCommandSlot&&) = delete;

  vk::CommandBuffer handle() const { return *cmd_; }
  const vk::raii::CommandBuffer& cmd() const { return cmd_; }

  // Resets and begins the command buffer with ONE_TIME_SUBMIT_BIT, attaching a
  // VK_EXT_debug_utils command buffer label prefixed with this slot's path
  // when debug utils is enabled.
  Result<ScopedCommandRecorder> BeginOneTime(std::string_view label = {});

 private:
  VulkanCommandSlot(std::shared_ptr<VulkanVideoDevice> device,
                    vk::raii::CommandPool pool, vk::raii::CommandBuffer cmd,
                    VkObjectPath path);

  // Destruction order (bottom-to-top): cmd_ -> pool_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  vk::raii::CommandPool pool_{nullptr};
  vk::raii::CommandBuffer cmd_{nullptr};
  VkObjectPath path_;
};

// RAII guard for vkCmdBeginVideoCodingKHR / vkCmdEndVideoCodingKHR.
class ScopedVideoCoding {
 public:
  ScopedVideoCoding(const vk::raii::CommandBuffer& cmd,
                    const vk::VideoBeginCodingInfoKHR& begin_info);
  ~ScopedVideoCoding();

  ScopedVideoCoding(const ScopedVideoCoding&) = delete;
  ScopedVideoCoding& operator=(const ScopedVideoCoding&) = delete;

 private:
  const vk::raii::CommandBuffer* cmd_ = nullptr;
};

}  // namespace cuttlefish
