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

#include <compare>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

#include "absl/strings/str_format.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Strongly typed monotonic sequence number tagged to prevent swaps across
// domains (frame vs control serials, slot indices, order hints, timeouts) and
// formatted uniformly via AbslStringify across command labels and logs.
template <typename Tag>
class Serial {
 public:
  constexpr Serial() = default;
  explicit constexpr Serial(uint64_t value) : value_(value) {}

  constexpr uint64_t value() const { return value_; }
  constexpr Serial Next() const { return Serial(value_ + 1); }

  friend constexpr bool operator==(Serial, Serial) = default;
  friend constexpr auto operator<=>(Serial, Serial) = default;

  template <typename Sink>
  friend void AbslStringify(Sink& sink, Serial serial) {
    absl::Format(&sink, "%s%u", Tag::kPrefix, serial.value_);
  }

 private:
  uint64_t value_ = 0;
};

struct FrameSerialTag {
  static constexpr std::string_view kPrefix = "f=";
};

struct ControlSerialTag {
  static constexpr std::string_view kPrefix = "ctl#";
};

using FrameSerial = Serial<FrameSerialTag>;
using ControlSerial = Serial<ControlSerialTag>;

// Tracks cross-queue synchronization and host completion for one in-flight
// frame slot (or control scope). Supports both binary semaphores (+ per-queue
// fences) and timeline semaphores behind one uniform API:
//   - Binary mode: tracks active transfer/encode fences via FrameSyncState and
//     recreates an orphaned signaled binary semaphore on Drain() if transfer
//     ran without a matching encode submission.
//   - Timeline mode: tracks monotonic signal values on a single timeline
//     semaphore with no fences.
//   - Both modes record an error (`HadError()`) on wait timeout/error while
//     preserving in-flight state so teardown can re-wait with an unbounded
//     timeout before destroying any Vulkan handle.
class FrameSyncTracker {
 public:
  static Result<FrameSyncTracker> Create(
      std::shared_ptr<VulkanVideoDevice> device, bool use_timeline_semaphore,
      VkObjectPath path);

  FrameSyncTracker(const FrameSyncTracker&) = delete;
  FrameSyncTracker& operator=(const FrameSyncTracker&) = delete;
  FrameSyncTracker(FrameSyncTracker&&) noexcept = default;
  FrameSyncTracker& operator=(FrameSyncTracker&&) = delete;

  // Stage 1: Submits staging copy on the compute/transfer queue.
  Result<void> SubmitTransfer(vk::CommandBuffer cmd, FrameSerial frame_serial);

  // Stage 2: Submits frame encode work on the encode queue, waiting on Stage 1
  // at `wait_stage`.
  Result<void> SubmitEncode(vk::CommandBuffer cmd,
                            vk::PipelineStageFlags2 wait_stage,
                            FrameSerial frame_serial);

  // Submits a standalone encode-queue control scope (init/reset) with no prior
  // transfer stage.
  Result<void> SubmitControl(vk::CommandBuffer cmd,
                             ControlSerial control_serial);

  // Waits for whatever subset of {transfer, encode} was actually submitted;
  // no-op when idle. If a binary-mode transfer was aborted before encode
  // (`kTransferPending`), replaces the signaled binary semaphore with a fresh
  // unsignaled one so `kIdle` always guarantees reuse readiness.
  Result<void> Drain(uint64_t timeout_ns);

  bool HadError() const { return had_error_; }
  std::string DebugString() const;

 private:
  enum class FrameSyncState {
    // No GPU work is currently submitted on this tracker.
    kIdle,
    // Stage 1 (transfer) was submitted; binary semaphore signal is not yet
    // consumed by an encode submission.
    kTransferPending,
    // Both Stage 1 (transfer) and Stage 2 (encode) were submitted; the transfer
    // semaphore signal is consumed by the encode submission.
    kTransferAndEncodePending,
    // Standalone Stage 2 (encode/control) was submitted without Stage 1.
    kEncodeOnlyPending,
  };

  struct TimelineState {
    vk::raii::Semaphore semaphore{nullptr};
    uint64_t next_value = 0;
    uint64_t transfer_value = 0;
    uint64_t in_flight_value = 0;

    Result<void> SubmitTransfer(VulkanVideoDevice& device,
                                vk::CommandBuffer cmd);
    Result<void> SubmitEncode(VulkanVideoDevice& device, vk::CommandBuffer cmd,
                              vk::PipelineStageFlags2 wait_stage,
                              bool after_transfer);
    Result<void> Wait(const VulkanVideoDevice& device, FrameSyncState state,
                      uint64_t timeout_ns, const VkObjectPath& path);
    std::string ModeDebugString() const;
  };

  struct BinaryState {
    vk::raii::Semaphore transfer_done{nullptr};
    vk::raii::Fence transfer_fence{nullptr};
    vk::raii::Fence encode_fence{nullptr};

    Result<void> SubmitTransfer(VulkanVideoDevice& device,
                                vk::CommandBuffer cmd);
    Result<void> SubmitEncode(VulkanVideoDevice& device, vk::CommandBuffer cmd,
                              vk::PipelineStageFlags2 wait_stage,
                              bool after_transfer);
    Result<void> Wait(const VulkanVideoDevice& device, FrameSyncState state,
                      uint64_t timeout_ns, const VkObjectPath& path);
    std::string ModeDebugString() const;
  };

  static std::string_view ToString(FrameSyncState state);

  FrameSyncTracker(std::shared_ptr<VulkanVideoDevice> device,
                   TimelineState primitives, VkObjectPath path);
  FrameSyncTracker(std::shared_ptr<VulkanVideoDevice> device,
                   BinaryState primitives, VkObjectPath path);

  // Destruction order (bottom-to-top): primitives_ -> device_.
  std::shared_ptr<VulkanVideoDevice> device_;
  std::variant<BinaryState, TimelineState> primitives_;
  VkObjectPath path_;
  FrameSyncState sync_state_ = FrameSyncState::kIdle;
  std::variant<FrameSerial, ControlSerial> serial_{FrameSerial()};
  bool had_error_ = false;
};

}  // namespace cuttlefish
