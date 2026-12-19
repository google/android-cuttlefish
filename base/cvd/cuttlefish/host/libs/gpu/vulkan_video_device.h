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
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"
#include "vulkan/vulkan_to_string.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

template <typename T>
Result<T> VkExpect(vk::ResultValue<T> rv, std::string_view op) {
  CF_EXPECTF(rv.result == vk::Result::eSuccess, "{} failed: {}", op,
             vk::to_string(rv.result));
  return std::move(rv.value);
}

inline Result<void> VkExpect(vk::Result res, std::string_view op) {
  CF_EXPECTF(res == vk::Result::eSuccess, "{} failed: {}", op,
             vk::to_string(res));
  return {};
}

// Converts a C VkVideoProfileInfoKHR to its vulkan.hpp value wrapper while
// preserving the caller's pNext chain.
vk::VideoProfileInfoKHR ToCppVideoProfile(const VkVideoProfileInfoKHR& profile);

// Hierarchical path naming a Vulkan object (e.g. "cf.av1#0/slot1/input"),
// threaded through resource factories so creation error messages and
// VK_EXT_debug_utils object names share one consistent scheme.
class VkObjectPath {
 public:
  explicit VkObjectPath(std::string root);

  VkObjectPath operator/(std::string_view leaf) const;
  VkObjectPath Indexed(std::string_view leaf, size_t index) const;
  const std::string& str() const { return path_; }

 private:
  std::string path_;
};

// Internal top-down Vulkan owner for AV1 video encoding.
//
// Owns Context -> Instance -> PhysicalDevice -> Device -> GuardedQueues in
// strict reverse-teardown order. Raw VkQueue handles and queue mutexes never
// leave this class; all queue submissions are serialized through Submit*().
// Shared among active encode sessions via std::shared_ptr so the VkDevice
// always outlives every child vk::raii resource. Thread-safe.
class VulkanVideoDevice
    : public std::enable_shared_from_this<VulkanVideoDevice> {
 public:
  // Returns the process-wide shared device, creating it on first success and
  // keeping it alive so probe + subsequent sessions share one VkDevice and
  // stable object handles. Fails if no physical device can encode AV1.
  static Result<std::shared_ptr<VulkanVideoDevice>> Get();

  ~VulkanVideoDevice();

  VulkanVideoDevice(const VulkanVideoDevice&) = delete;
  VulkanVideoDevice& operator=(const VulkanVideoDevice&) = delete;

  const vk::raii::Device& device() const { return device_; }
  uint32_t encode_queue_family() const { return encode_queue_family_; }
  uint32_t compute_queue_family() const { return compute_queue_family_; }
  const VulkanAv1Capabilities& av1_capabilities() const {
    return av1_capabilities_;
  }
  bool supports_timeline_semaphore() const {
    return av1_capabilities_.supports_timeline_semaphore;
  }
  bool supports_gpu_image_conversion() const {
    return av1_capabilities_.supports_gpu_image_conversion;
  }
  uint32_t max_storage_buffer_range() const {
    return av1_capabilities_.max_storage_buffer_range;
  }
  bool debug_utils_enabled() const { return debug_utils_enabled_; }

  // Attaches a debug name to a Vulkan handle via VK_EXT_debug_utils. No-op
  // when VK_EXT_debug_utils is unavailable or `handle` is null.
  template <typename Handle>
  void SetName(Handle handle, std::string_view name) const {
    if (!debug_utils_enabled_ || !handle) {
      return;
    }
    using CType = typename Handle::CType;
    const CType raw = static_cast<CType>(handle);
    uint64_t encoded = 0;
    if constexpr (std::is_pointer_v<CType>) {
      encoded = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(raw));
    } else {
      encoded = static_cast<uint64_t>(raw);
    }
    SetObjectName(Handle::objectType, encoded, name);
  }

  // Unwraps a vk::raii creation result, tags any error with `path`, and
  // attaches `path` as its VK_EXT_debug_utils object name.
  template <typename T>
  Result<T> Named(vk::ResultValue<T> created, std::string_view op,
                  const VkObjectPath& path) const {
    T handle = CF_EXPECTF(VkExpect(std::move(created), op), "{}", path.str());
    SetName(*handle, path.str());
    return handle;
  }

  // Returns a memory type index matching all bits in `required` (preferring
  // one that also has all bits in `preferred`), along with whether that type
  // is host-coherent.
  struct MemoryTypeSelection {
    uint32_t index = 0;
    bool host_coherent = false;
  };
  Result<MemoryTypeSelection> SelectMemoryType(
      uint32_t type_bits, vk::MemoryPropertyFlags required,
      vk::MemoryPropertyFlags preferred) const;

  // Synchronization object factories (create + tag errors + name in one step).
  Result<vk::raii::Semaphore> CreateBinarySemaphore(
      const VkObjectPath& path) const;
  Result<vk::raii::Semaphore> CreateTimelineSemaphore(
      const VkObjectPath& path, uint64_t initial_value = 0) const;
  Result<vk::raii::Fence> CreateFence(const VkObjectPath& path) const;

  // Queue submission helpers. All external queue synchronization is handled
  // internally.
  Result<void> SubmitTransferBinary(vk::CommandBuffer cmd,
                                    vk::Semaphore signal_semaphore,
                                    vk::Fence signal_fence);
  Result<void> SubmitTransferTimeline(vk::CommandBuffer cmd,
                                      vk::Semaphore timeline_semaphore,
                                      uint64_t signal_value);

  // `wait_semaphore` may be null for standalone encode control scopes.
  Result<void> SubmitEncodeBinary(vk::CommandBuffer cmd,
                                  vk::Semaphore wait_semaphore,
                                  vk::PipelineStageFlags2 wait_stage,
                                  vk::Fence signal_fence);
  // `wait_value` may be 0 for standalone encode control scopes.
  Result<void> SubmitEncodeTimeline(vk::CommandBuffer cmd,
                                    vk::Semaphore timeline_semaphore,
                                    uint64_t wait_value,
                                    vk::PipelineStageFlags2 wait_stage,
                                    uint64_t signal_value);

  // Host wait/reset helpers.
  Result<void> WaitFences(std::span<const vk::Fence> fences,
                          uint64_t timeout_ns) const;
  Result<void> ResetFences(std::span<const vk::Fence> fences) const;
  Result<void> WaitTimeline(vk::Semaphore timeline_semaphore, uint64_t value,
                            uint64_t timeout_ns) const;

 private:
  class GuardedQueue {
   public:
    GuardedQueue(vk::raii::Queue queue, std::shared_ptr<std::mutex> mutex);
    Result<void> Submit2(const vk::SubmitInfo2& submit_info, vk::Fence fence);

   private:
    vk::raii::Queue queue_;
    std::shared_ptr<std::mutex> mutex_;
  };

  static Result<std::shared_ptr<VulkanVideoDevice>> Create();

  VulkanVideoDevice(
      vk::raii::Context vk_ctx, vk::raii::Instance instance,
      std::optional<vk::raii::DebugUtilsMessengerEXT> debug_messenger,
      bool debug_utils_enabled, vk::raii::PhysicalDevice physical_device,
      VulkanAv1Capabilities av1_capabilities, vk::raii::Device device,
      uint32_t encode_queue_family, uint32_t compute_queue_family,
      GuardedQueue encode_queue, GuardedQueue compute_queue);

  void SetObjectName(vk::ObjectType object_type, uint64_t object_handle,
                     std::string_view name) const;

  // Strictly top-down declaration order (destroyed bottom-to-top):
  // compute_queue_ -> encode_queue_ -> device_ -> physical_device_ ->
  // debug_messenger_ -> instance_ -> vk_ctx_.
  vk::raii::Context vk_ctx_;
  vk::raii::Instance instance_;
  std::optional<vk::raii::DebugUtilsMessengerEXT> debug_messenger_;
  bool debug_utils_enabled_ = false;
  vk::raii::PhysicalDevice physical_device_;
  vk::PhysicalDeviceMemoryProperties memory_properties_ = {};
  VulkanAv1Capabilities av1_capabilities_;
  vk::raii::Device device_;
  uint32_t encode_queue_family_ = 0;
  uint32_t compute_queue_family_ = 0;
  GuardedQueue encode_queue_;
  GuardedQueue compute_queue_;
};

}  // namespace cuttlefish
