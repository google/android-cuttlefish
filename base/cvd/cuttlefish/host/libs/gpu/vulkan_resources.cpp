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

#include "cuttlefish/host/libs/gpu/vulkan_resources.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/strings/str_cat.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void RecordImageBarriers(
    const vk::raii::CommandBuffer& cmd,
    std::span<const vk::ImageMemoryBarrier2> barriers) {
  if (barriers.empty()) {
    return;
  }
  const vk::DependencyInfo dep_info{
      .imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size()),
      .pImageMemoryBarriers = barriers.data(),
  };
  cmd.pipelineBarrier2(dep_info);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::DeviceMemory>
AllocateDeviceMemory(const VulkanVideoDevice& device,
                     const vk::MemoryRequirements& requirements,
                     vk::MemoryPropertyFlags required,
                     vk::MemoryPropertyFlags preferred,
                     const VkObjectPath& path) {
  const VulkanVideoDevice::MemoryTypeSelection selection = CF_EXPECTF(
      device.SelectMemoryType(requirements.memoryTypeBits, required, preferred),
      "{}", path.str());
  const vk::MemoryAllocateInfo allocate_info{
      .allocationSize = requirements.size,
      .memoryTypeIndex = selection.index,
  };
  return device.Named(device.device().allocateMemory(allocate_info),
                      "vkAllocateMemory", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<MappedVulkanBuffer>
MappedVulkanBuffer::Create(std::shared_ptr<VulkanVideoDevice> device,
                           const vk::BufferCreateInfo& info,
                           VulkanHostAccess access, const VkObjectPath& path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  vk::raii::Buffer buffer = CF_EXPECT(device->Named(
      device->device().createBuffer(info), "vkCreateBuffer", path));

  const vk::MemoryRequirements reqs = buffer.getMemoryRequirements();
  const vk::MemoryPropertyFlags required =
      vk::MemoryPropertyFlagBits::eHostVisible;

  std::optional<VulkanVideoDevice::MemoryTypeSelection> selection;
  if (access == VulkanHostAccess::kReadbackCached) {
    // Prefer host-cached + coherent, then host-cached (explicit invalidate),
    // then host-coherent as last resort.
    Result<VulkanVideoDevice::MemoryTypeSelection> cached_coherent =
        device->SelectMemoryType(
            reqs.memoryTypeBits,
            required | vk::MemoryPropertyFlagBits::eHostCached,
            vk::MemoryPropertyFlagBits::eHostCoherent);
    if (cached_coherent.has_value()) {
      selection = *cached_coherent;
    }
  }
  if (!selection.has_value()) {
    selection = CF_EXPECTF(
        device->SelectMemoryType(reqs.memoryTypeBits, required,
                                 vk::MemoryPropertyFlagBits::eHostCoherent),
        "{}", path.str());
  }

  const vk::MemoryAllocateInfo allocate_info{
      .allocationSize = reqs.size,
      .memoryTypeIndex = selection->index,
  };
  vk::raii::DeviceMemory memory =
      CF_EXPECT(device->Named(device->device().allocateMemory(allocate_info),
                              "vkAllocateMemory", path / "mem"));
  CF_EXPECTF(VkExpect(buffer.bindMemory(*memory, 0), "vkBindBufferMemory"),
             "{}", path.str());

  void* const data =
      CF_EXPECTF(VkExpect(memory.mapMemory(0, VK_WHOLE_SIZE), "vkMapMemory"),
                 "{}", path.str());
  CF_EXPECT_NE(data, nullptr, path.str() << ": vkMapMemory returned null");

  return MappedVulkanBuffer(std::move(device), std::move(memory),
                            std::move(buffer), static_cast<uint8_t*>(data),
                            info.size, selection->host_coherent);
}

MappedVulkanBuffer::MappedVulkanBuffer(
    std::shared_ptr<VulkanVideoDevice> device, vk::raii::DeviceMemory memory,
    vk::raii::Buffer buffer, uint8_t* mapped, vk::DeviceSize size,
    bool host_coherent)
    : device_(std::move(device)),
      memory_(std::move(memory)),
      buffer_(std::move(buffer)),
      mapped_(mapped),
      size_(size),
      host_coherent_(host_coherent) {}

MappedVulkanBuffer::~MappedVulkanBuffer() { Unmap(); }

MappedVulkanBuffer::MappedVulkanBuffer(MappedVulkanBuffer&& other) noexcept
    : device_(std::move(other.device_)),
      memory_(std::move(other.memory_)),
      buffer_(std::move(other.buffer_)),
      mapped_(std::exchange(other.mapped_, nullptr)),
      size_(std::exchange(other.size_, 0)),
      host_coherent_(other.host_coherent_) {}

MappedVulkanBuffer& MappedVulkanBuffer::operator=(
    MappedVulkanBuffer&& other) noexcept {
  if (this != &other) {
    Unmap();
    // Destroy buffer and memory before releasing the previous device reference.
    buffer_ = std::move(other.buffer_);
    memory_ = std::move(other.memory_);
    device_ = std::move(other.device_);
    mapped_ = std::exchange(other.mapped_, nullptr);
    size_ = std::exchange(other.size_, 0);
    host_coherent_ = other.host_coherent_;
  }
  return *this;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void MappedVulkanBuffer::Unmap() {
  if (mapped_ != nullptr && static_cast<bool>(*memory_)) {
    memory_.unmapMemory();
    mapped_ = nullptr;
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> MappedVulkanBuffer::FlushMapped()
    const {
  if (!host_coherent_) {
    const vk::MappedMemoryRange range{
        .memory = *memory_,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    CF_EXPECT(VkExpect(device_->device().flushMappedMemoryRanges(range),
                       "vkFlushMappedMemoryRanges"));
  }
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> MappedVulkanBuffer::WriteAndFlush(
    std::span<const uint8_t> data) {
  CF_EXPECT_NE(device_, nullptr, "Mapped buffer has no device");
  CF_EXPECT_NE(mapped_, nullptr, "Mapped buffer is not initialized");
  CF_EXPECT_LE(data.size(), size_, "Write exceeds mapped buffer size");
  if (!data.empty()) {
    memcpy(mapped_, data.data(), data.size());
  }
  return FlushMapped();
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
MappedVulkanBuffer::WriteRowsAndFlush(const uint8_t* src,
                                      size_t src_stride_bytes, size_t row_bytes,
                                      size_t row_count) {
  CF_EXPECT_NE(device_, nullptr, "Mapped buffer has no device");
  CF_EXPECT_NE(mapped_, nullptr, "Mapped buffer is not initialized");
  CF_EXPECT_GE(src_stride_bytes, row_bytes,
               "Source stride smaller than row size");
  if (row_bytes > 0 && row_count > 0) {
    CF_EXPECT_NE(src, nullptr, "Source pixel pointer is null");
    CF_EXPECT_LE(row_bytes, size_ / row_count,
                 "Row write exceeds mapped buffer size");
    if (src_stride_bytes == row_bytes) {
      memcpy(mapped_, src, row_bytes * row_count);
    } else {
      for (size_t row = 0; row < row_count; row++) {
        memcpy(mapped_ + row * row_bytes, src + row * src_stride_bytes,
               row_bytes);
      }
    }
  }
  return FlushMapped();
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::span<const uint8_t>>
MappedVulkanBuffer::InvalidateAndRead(size_t offset, size_t length) const {
  CF_EXPECT_NE(device_, nullptr, "Mapped buffer has no device");
  CF_EXPECT_NE(mapped_, nullptr, "Mapped buffer is not initialized");
  CF_EXPECT_LE(offset, size_, "Read offset exceeds mapped buffer size");
  CF_EXPECT_LE(length, size_ - offset, "Read range exceeds mapped buffer size");
  if (!host_coherent_) {
    const vk::MappedMemoryRange range{
        .memory = *memory_,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    CF_EXPECT(VkExpect(device_->device().invalidateMappedMemoryRanges(range),
                       "vkInvalidateMappedMemoryRanges"));
  }
  return std::span<const uint8_t>(mapped_ + offset, length);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void MappedVulkanBuffer::RecordBarrier(
    const vk::raii::CommandBuffer& cmd, VkSyncScope src,
    VkSyncScope dst) const {
  const vk::BufferMemoryBarrier2 barrier{
      .srcStageMask = src.stage,
      .srcAccessMask = src.access,
      .dstStageMask = dst.stage,
      .dstAccessMask = dst.access,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .buffer = *buffer_,
      .offset = 0,
      .size = VK_WHOLE_SIZE,
  };
  const vk::DependencyInfo dep_info{
      .bufferMemoryBarrierCount = 1,
      .pBufferMemoryBarriers = &barrier,
  };
  cmd.pipelineBarrier2(dep_info);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VulkanImage> VulkanImage::Create(
    std::shared_ptr<VulkanVideoDevice> device,
    const vk::ImageCreateInfo& image_info, vk::ImageViewType view_type,
    uint32_t layer_count, const VkObjectPath& path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  CF_EXPECT_GT(layer_count, 0u, path.str() << ": image must have >= 1 layer");

  vk::raii::Image image = CF_EXPECT(device->Named(
      device->device().createImage(image_info), "vkCreateImage", path));

  const vk::MemoryRequirements reqs = image.getMemoryRequirements();
  vk::raii::DeviceMemory memory = CF_EXPECT(AllocateDeviceMemory(
      *device, reqs, vk::MemoryPropertyFlags{},
      vk::MemoryPropertyFlagBits::eDeviceLocal, path / "mem"));
  CF_EXPECTF(VkExpect(image.bindMemory(*memory, 0), "vkBindImageMemory"), "{}",
             path.str());

  // Create a single view spanning all `layer_count` array layers so layered
  // video DPB resources address slots via VkVideoPictureResourceInfoKHR's
  // baseArrayLayer (per the Vulkan Video layered-DPB specification).
  const vk::ImageViewCreateInfo view_info{
      .image = *image,
      .viewType = view_type,
      .format = image_info.format,
      .subresourceRange =
          {
              .aspectMask = vk::ImageAspectFlagBits::eColor,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = layer_count,
          },
  };
  vk::raii::ImageView view =
      CF_EXPECT(device->Named(device->device().createImageView(view_info),
                              "vkCreateImageView", path / "view"));
  return VulkanImage(std::move(device), std::move(memory), std::move(image),
                     std::move(view), layer_count);
}

VulkanImage::VulkanImage(std::shared_ptr<VulkanVideoDevice> device,
                         vk::raii::DeviceMemory memory, vk::raii::Image image,
                         vk::raii::ImageView view, uint32_t layer_count)
    : device_(std::move(device)),
      memory_(std::move(memory)),
      image_(std::move(image)),
      view_(std::move(view)),
      layer_count_(layer_count) {}

vk::ImageMemoryBarrier2 VulkanImage::TransitionBarrier(
    vk::ImageLayout old_layout, vk::ImageLayout new_layout, VkSyncScope src,
    VkSyncScope dst) const {
  return vk::ImageMemoryBarrier2{
      .srcStageMask = src.stage,
      .srcAccessMask = src.access,
      .dstStageMask = dst.stage,
      .dstAccessMask = dst.access,
      .oldLayout = old_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
      .image = *image_,
      .subresourceRange =
          {
              .aspectMask = vk::ImageAspectFlagBits::eColor,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = layer_count_,
          },
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void VulkanImage::RecordTransition(
    const vk::raii::CommandBuffer& cmd, vk::ImageLayout old_layout,
    vk::ImageLayout new_layout, VkSyncScope src, VkSyncScope dst) const {
  const vk::ImageMemoryBarrier2 barrier =
      TransitionBarrier(old_layout, new_layout, src, dst);
  RecordImageBarriers(cmd,
                      std::span<const vk::ImageMemoryBarrier2>(&barrier, 1));
}

void VulkanImage::RecordBarrier(const vk::raii::CommandBuffer& cmd,
                                vk::ImageLayout layout, VkSyncScope src,
                                VkSyncScope dst) const {
  RecordTransition(cmd, layout, layout, src, dst);
}

ScopedCommandRecorder::ScopedCommandRecorder(const vk::raii::CommandBuffer& cmd,
                                             bool has_debug_label)
    : cmd_(&cmd), has_debug_label_(has_debug_label) {}

ScopedCommandRecorder::ScopedCommandRecorder(
    ScopedCommandRecorder&& other) noexcept
    : cmd_(std::exchange(other.cmd_, nullptr)),
      has_debug_label_(std::exchange(other.has_debug_label_, false)),
      ended_(std::exchange(other.ended_, true)) {}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI ScopedCommandRecorder&
ScopedCommandRecorder::operator=(ScopedCommandRecorder&& other) noexcept {
  if (this != &other) {
    if (!ended_ && cmd_ != nullptr) {
      CloseDebugLabel();
      (void)cmd_->end();
    }
    cmd_ = std::exchange(other.cmd_, nullptr);
    has_debug_label_ = std::exchange(other.has_debug_label_, false);
    ended_ = std::exchange(other.ended_, true);
  }
  return *this;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI ScopedCommandRecorder::~ScopedCommandRecorder() {
  if (!ended_ && cmd_ != nullptr) {
    CloseDebugLabel();
    (void)cmd_->end();
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void ScopedCommandRecorder::CloseDebugLabel() {
  if (has_debug_label_ && cmd_ != nullptr) {
    cmd_->endDebugUtilsLabelEXT();
    has_debug_label_ = false;
  }
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> ScopedCommandRecorder::End() {
  CF_EXPECT(!ended_, "Command buffer already ended");
  ended_ = true;
  CloseDebugLabel();
  return VkExpect(cmd_->end(), "vkEndCommandBuffer");
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VulkanCommandSlot>
VulkanCommandSlot::Create(std::shared_ptr<VulkanVideoDevice> device,
                          uint32_t queue_family, VkObjectPath path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  const vk::CommandPoolCreateInfo pool_info{
      .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
      .queueFamilyIndex = queue_family,
  };
  vk::raii::CommandPool pool =
      CF_EXPECT(device->Named(device->device().createCommandPool(pool_info),
                              "vkCreateCommandPool", path / "pool"));

  const vk::CommandBufferAllocateInfo alloc_info{
      .commandPool = *pool,
      .level = vk::CommandBufferLevel::ePrimary,
      .commandBufferCount = 1,
  };
  std::vector<vk::raii::CommandBuffer> buffers =
      CF_EXPECTF(VkExpect(device->device().allocateCommandBuffers(alloc_info),
                          "vkAllocateCommandBuffers"),
                 "{}", path.str());
  CF_EXPECT_EQ(buffers.size(), 1u,
               path.str() << ": expected one allocated command buffer");
  device->SetName(*buffers[0], (path / "cmd").str());
  return VulkanCommandSlot(std::move(device), std::move(pool),
                           std::move(buffers[0]), std::move(path));
}

VulkanCommandSlot::VulkanCommandSlot(std::shared_ptr<VulkanVideoDevice> device,
                                     vk::raii::CommandPool pool,
                                     vk::raii::CommandBuffer cmd,
                                     VkObjectPath path)
    : device_(std::move(device)),
      pool_(std::move(pool)),
      cmd_(std::move(cmd)),
      path_(std::move(path)) {}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<ScopedCommandRecorder>
VulkanCommandSlot::BeginOneTime(std::string_view label) {
  CF_EXPECTF(VkExpect(cmd_.reset(), "vkResetCommandBuffer"), "{}", path_.str());
  const vk::CommandBufferBeginInfo begin_info{
      .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
  };
  CF_EXPECTF(VkExpect(cmd_.begin(begin_info), "vkBeginCommandBuffer"), "{}",
             path_.str());

  bool has_debug_label = false;
  if (device_ != nullptr && device_->debug_utils_enabled() &&
      cmd_.getDispatcher()->vkCmdBeginDebugUtilsLabelEXT != nullptr &&
      cmd_.getDispatcher()->vkCmdEndDebugUtilsLabelEXT != nullptr) {
    const std::string full_label =
        label.empty() ? path_.str() : absl::StrCat(path_.str(), " ", label);
    const vk::DebugUtilsLabelEXT label_info{
        .pLabelName = full_label.c_str(),
    };
    cmd_.beginDebugUtilsLabelEXT(label_info);
    has_debug_label = true;
  }
  return ScopedCommandRecorder(cmd_, has_debug_label);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI ScopedVideoCoding::ScopedVideoCoding(
    const vk::raii::CommandBuffer& cmd,
    const vk::VideoBeginCodingInfoKHR& begin_info)
    : cmd_(&cmd) {
  cmd_->beginVideoCodingKHR(begin_info);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI ScopedVideoCoding::~ScopedVideoCoding() {
  if (cmd_ != nullptr) {
    const vk::VideoEndCodingInfoKHR end_info{};
    cmd_->endVideoCodingKHR(end_info);
  }
}

}  // namespace cuttlefish
