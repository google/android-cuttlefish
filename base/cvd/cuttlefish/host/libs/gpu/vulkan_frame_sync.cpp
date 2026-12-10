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

#include "cuttlefish/host/libs/gpu/vulkan_frame_sync.h"

#include <stdint.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "absl/container/inlined_vector.h"
#include "absl/strings/str_format.h"
#include "vulkan/vulkan.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

std::string_view FrameSyncTracker::ToString(FrameSyncState state) {
  switch (state) {
    case FrameSyncState::kIdle:
      return "kIdle";
    case FrameSyncState::kTransferPending:
      return "kTransferPending";
    case FrameSyncState::kTransferAndEncodePending:
      return "kTransferAndEncodePending";
    case FrameSyncState::kEncodeOnlyPending:
      return "kEncodeOnlyPending";
  }
  return "kUnknown";
}

Result<void> FrameSyncTracker::TimelineState::SubmitTransfer(
    VulkanVideoDevice& device, vk::CommandBuffer cmd) {
  const uint64_t val = next_value + 1;
  CF_EXPECT(device.SubmitTransferTimeline(cmd, *semaphore, val));
  next_value = val;
  transfer_value = val;
  in_flight_value = val;
  return {};
}

Result<void> FrameSyncTracker::TimelineState::SubmitEncode(
    VulkanVideoDevice& device, vk::CommandBuffer cmd,
    vk::PipelineStageFlags2 wait_stage, bool after_transfer) {
  const uint64_t wait_val = after_transfer ? transfer_value : 0;
  const uint64_t sig_val = next_value + 1;
  CF_EXPECT(device.SubmitEncodeTimeline(cmd, *semaphore, wait_val, wait_stage,
                                        sig_val));
  next_value = sig_val;
  transfer_value = 0;
  in_flight_value = sig_val;
  return {};
}

Result<void> FrameSyncTracker::TimelineState::Wait(
    const VulkanVideoDevice& device, FrameSyncState /*state*/,
    uint64_t timeout_ns, const VkObjectPath& /*path*/) {
  CF_EXPECT(device.WaitTimeline(*semaphore, in_flight_value, timeout_ns));
  transfer_value = 0;
  in_flight_value = 0;
  return {};
}

std::string FrameSyncTracker::TimelineState::ModeDebugString() const {
  return absl::StrFormat("timeline(val=%u)", in_flight_value);
}

Result<void> FrameSyncTracker::BinaryState::SubmitTransfer(
    VulkanVideoDevice& device, vk::CommandBuffer cmd) {
  return device.SubmitTransferBinary(cmd, *transfer_done, *transfer_fence);
}

Result<void> FrameSyncTracker::BinaryState::SubmitEncode(
    VulkanVideoDevice& device, vk::CommandBuffer cmd,
    vk::PipelineStageFlags2 wait_stage, bool after_transfer) {
  const vk::Semaphore wait_sem =
      after_transfer ? *transfer_done : vk::Semaphore{};
  return device.SubmitEncodeBinary(cmd, wait_sem, wait_stage, *encode_fence);
}

Result<void> FrameSyncTracker::BinaryState::Wait(
    const VulkanVideoDevice& device, FrameSyncState state, uint64_t timeout_ns,
    const VkObjectPath& path) {
  absl::InlinedVector<vk::Fence, 2> active_fences;
  if (state == FrameSyncState::kTransferPending ||
      state == FrameSyncState::kTransferAndEncodePending) {
    active_fences.push_back(*transfer_fence);
  }
  if (state == FrameSyncState::kTransferAndEncodePending ||
      state == FrameSyncState::kEncodeOnlyPending) {
    active_fences.push_back(*encode_fence);
  }
  if (!active_fences.empty()) {
    CF_EXPECT(device.WaitFences(active_fences, timeout_ns));
  }

  // All queue operations referencing transfer_done have completed. If transfer
  // ran without encode (`kTransferPending`), allocate a fresh unsignaled
  // binary semaphore before resetting fences so a semaphore creation failure
  // leaves transfer_fence signaled and subsequent teardown Drain(UINT64_MAX)
  // will not deadlock on an already-reset fence.
  std::optional<vk::raii::Semaphore> replacement_transfer_done;
  if (state == FrameSyncState::kTransferPending) {
    replacement_transfer_done =
        CF_EXPECT(device.CreateBinarySemaphore(path / "transfer_done"));
  }

  if (!active_fences.empty()) {
    CF_EXPECT(device.ResetFences(active_fences));
  }

  if (replacement_transfer_done.has_value()) {
    transfer_done = std::move(*replacement_transfer_done);
  }
  return {};
}

std::string FrameSyncTracker::BinaryState::ModeDebugString() const {
  return "binary";
}

Result<FrameSyncTracker> FrameSyncTracker::Create(
    std::shared_ptr<VulkanVideoDevice> device, bool use_timeline_semaphore,
    VkObjectPath path) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  if (use_timeline_semaphore) {
    TimelineState primitives{
        .semaphore = CF_EXPECT(
            device->CreateTimelineSemaphore(path / "timeline_sem", 0)),
    };
    return FrameSyncTracker(std::move(device), std::move(primitives),
                            std::move(path));
  }

  BinaryState primitives{
      .transfer_done =
          CF_EXPECT(device->CreateBinarySemaphore(path / "transfer_done")),
      .transfer_fence = CF_EXPECT(device->CreateFence(path / "transfer_fence")),
      .encode_fence = CF_EXPECT(device->CreateFence(path / "encode_fence")),
  };
  return FrameSyncTracker(std::move(device), std::move(primitives),
                          std::move(path));
}

FrameSyncTracker::FrameSyncTracker(std::shared_ptr<VulkanVideoDevice> device,
                                   TimelineState primitives, VkObjectPath path)
    : device_(std::move(device)),
      primitives_(std::move(primitives)),
      path_(std::move(path)) {}

FrameSyncTracker::FrameSyncTracker(std::shared_ptr<VulkanVideoDevice> device,
                                   BinaryState primitives, VkObjectPath path)
    : device_(std::move(device)),
      primitives_(std::move(primitives)),
      path_(std::move(path)) {}

Result<void> FrameSyncTracker::SubmitTransfer(vk::CommandBuffer cmd,
                                              FrameSerial frame_serial) {
  CF_EXPECT_NE(device_, nullptr, "Sync tracker has no device");
  CF_EXPECTF(!had_error_, "{}: cannot submit transfer after prior wait failure",
             DebugString());
  CF_EXPECTF(sync_state_ == FrameSyncState::kIdle,
             "{}: illegal transfer submit (expected kIdle)", DebugString());

  CF_EXPECT(std::visit(
      [&](auto& p) -> Result<void> { return p.SubmitTransfer(*device_, cmd); },
      primitives_));
  serial_ = frame_serial;
  sync_state_ = FrameSyncState::kTransferPending;
  return {};
}

Result<void> FrameSyncTracker::SubmitEncode(vk::CommandBuffer cmd,
                                            vk::PipelineStageFlags2 wait_stage,
                                            FrameSerial frame_serial) {
  CF_EXPECT_NE(device_, nullptr, "Sync tracker has no device");
  CF_EXPECTF(!had_error_, "{}: cannot submit encode after prior wait failure",
             DebugString());
  CF_EXPECTF(sync_state_ == FrameSyncState::kTransferPending,
             "{}: illegal encode submit (expected kTransferPending)",
             DebugString());

  CF_EXPECT(std::visit(
      [&](auto& p) -> Result<void> {
        return p.SubmitEncode(*device_, cmd, wait_stage,
                              /*after_transfer=*/true);
      },
      primitives_));
  serial_ = frame_serial;
  sync_state_ = FrameSyncState::kTransferAndEncodePending;
  return {};
}

Result<void> FrameSyncTracker::SubmitControl(vk::CommandBuffer cmd,
                                             ControlSerial control_serial) {
  CF_EXPECT_NE(device_, nullptr, "Sync tracker has no device");
  CF_EXPECTF(!had_error_, "{}: cannot submit control after prior wait failure",
             DebugString());
  CF_EXPECTF(sync_state_ == FrameSyncState::kIdle,
             "{}: illegal control submit (expected kIdle)", DebugString());

  CF_EXPECT(std::visit(
      [&](auto& p) -> Result<void> {
        return p.SubmitEncode(*device_, cmd,
                              vk::PipelineStageFlagBits2::eVideoEncodeKHR,
                              /*after_transfer=*/false);
      },
      primitives_));
  serial_ = control_serial;
  sync_state_ = FrameSyncState::kEncodeOnlyPending;
  return {};
}

Result<void> FrameSyncTracker::Drain(uint64_t timeout_ns) {
  if (sync_state_ == FrameSyncState::kIdle) {
    return {};
  }
  CF_EXPECT_NE(device_, nullptr, "Sync tracker has no device");

  const Result<void> wait = std::visit(
      [&](auto& p) -> Result<void> {
        return p.Wait(*device_, sync_state_, timeout_ns, path_);
      },
      primitives_);
  if (!wait.has_value()) {
    had_error_ = true;
    return CF_ERR(DebugString() << ": " << wait.error());
  }
  sync_state_ = FrameSyncState::kIdle;
  had_error_ = false;
  return {};
}

std::string FrameSyncTracker::DebugString() const {
  const std::string serial_str = std::visit(
      [](auto s) -> std::string { return absl::StrFormat("%v", s); }, serial_);
  const std::string mode_str = std::visit(
      [](const auto& p) -> std::string { return p.ModeDebugString(); },
      primitives_);
  return absl::StrFormat("%s %s state=%s had_error=%s %s", path_.str(),
                         serial_str, ToString(sync_state_),
                         had_error_ ? "true" : "false", mode_str);
}

}  // namespace cuttlefish
