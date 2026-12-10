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

#include "cuttlefish/host/libs/gpu/vulkan_av1_encode_session.h"

#include <drm/drm_fourcc.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/base/thread_annotations.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/synchronization/mutex.h"
#include "libyuv/convert_from_argb.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_pipeline.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_syntax.h"
#include "cuttlefish/host/libs/gpu/vulkan_frame_sync.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr uint64_t kFenceTimeoutNs = 5'000'000'000;
constexpr size_t kRgbaBytesPerPixel = 4;

enum class SlotOwner {
  kFree,
  kProducer,
  kQueued,
  kWorker,
  kError,
};

std::string_view ToString(SlotOwner owner) {
  switch (owner) {
    case SlotOwner::kFree:
      return "kFree";
    case SlotOwner::kProducer:
      return "kProducer";
    case SlotOwner::kQueued:
      return "kQueued";
    case SlotOwner::kWorker:
      return "kWorker";
    case SlotOwner::kError:
      return "kError";
  }
  return "kUnknown";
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
// padding added for `config.coded_extent`.
Result<void> ConvertRgbaToNv12(const VulkanAv1FrameInput& frame,
                               const VulkanAv1EncodeConfig& config,
                               std::span<uint8_t> destination) {
  const size_t visible_width = config.width;
  const size_t visible_height = config.height;
  const size_t coded_width = config.coded_extent.width;
  const size_t coded_height = config.coded_extent.height;

  CF_EXPECT_NE(frame.pixels.data(), nullptr, "Source pixel buffer is null");
  CF_EXPECT_NE(destination.data(), nullptr, "Destination NV12 buffer is null");
  CF_EXPECT_GT(visible_width, 0u, "Visible width must be positive");
  CF_EXPECT_GT(visible_height, 0u, "Visible height must be positive");
  CF_EXPECT_GE(coded_width, visible_width,
               "Coded width must cover visible width");
  CF_EXPECT_GE(coded_height, visible_height,
               "Coded height must cover visible height");
  CF_EXPECT_EQ(coded_width % 2, 0u, "Coded width must be even");
  CF_EXPECT_EQ(coded_height % 2, 0u, "Coded height must be even");
  CF_EXPECT_GE(frame.source_stride_pixels, config.width,
               "Source stride must cover visible width");
  const libyuv::ArgbConstants* const constants =
      CF_EXPECT(Bt709MatrixForDrmFormat(frame.drm_format));

  const size_t source_stride_bytes =
      static_cast<size_t>(frame.source_stride_pixels) * kRgbaBytesPerPixel;
  const size_t max_int = static_cast<size_t>(std::numeric_limits<int>::max());
  CF_EXPECT_LE(source_stride_bytes, max_int, "Source stride exceeds int range");
  CF_EXPECT_LE(coded_width, max_int, "Coded width exceeds int range");
  CF_EXPECT_LE(coded_height, max_int, "Coded height exceeds int range");

  const size_t min_source_bytes = (visible_height - 1) * source_stride_bytes +
                                  visible_width * kRgbaBytesPerPixel;
  CF_EXPECT_GE(frame.pixels.size(), min_source_bytes,
               "Source buffer too small for frame geometry");

  const size_t required_dst = coded_width * coded_height * 3 / 2;
  CF_EXPECT_GE(destination.size(), required_dst,
               "Destination buffer too small for NV12 frame");

  uint8_t* const dst_y = destination.data();
  uint8_t* const dst_uv = dst_y + coded_width * coded_height;
  CF_EXPECT_EQ(
      libyuv::ARGBToNV12Matrix(
          frame.pixels.data(), static_cast<int>(source_stride_bytes), dst_y,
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

struct VulkanBitstreamRange {
  size_t offset = 0;
  size_t size = 0;
};

std::string_view RateControlModeName(
    VkVideoEncodeRateControlModeFlagBitsKHR mode) {
  switch (mode) {
    case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR:
      return "default";
    case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR:
      return "disabled";
    case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR:
      return "cbr";
    case VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR:
      return "vbr";
    default:
      return "unknown";
  }
}

bool ProbeVulkanAv1Encode() {
  const Result<std::shared_ptr<VulkanVideoDevice>> device =
      VulkanVideoDevice::Get();
  if (!device.has_value()) {
    VLOG(1) << "Vulkan AV1 encode not available: " << device.error();
    return false;
  }
  const VkExtent2D max_extent = (*device)->av1_capabilities().max_coded_extent;
  LOG(INFO) << "Vulkan AV1 encode available, up to " << max_extent.width << "x"
            << max_extent.height
            << ((*device)->supports_timeline_semaphore()
                    ? " (timeline semaphores supported)"
                    : " (binary semaphores only)");
  return true;
}

}  // namespace

bool IsVulkanAv1EncodeSupported() {
  static const bool supported = ProbeVulkanAv1Encode();
  return supported;
}

struct VulkanAv1EncodeSession::Impl {
  struct InFlightWork {
    size_t slot_index = 0;
    Av1FramePlan plan;
    VulkanAv1FrameMetadata metadata;
  };

  Impl(VulkanAv1Pipeline pipeline, VulkanAv1SessionCallbacks callbacks)
      : pipeline_(std::move(pipeline)),
        slot_owner_(pipeline_.slot_count(), SlotOwner::kFree),
        callbacks_(std::move(callbacks)) {
    worker_ = std::thread([this]() { WorkerLoop(); });
  }

  ~Impl() { StopAndDrain(/*discard_callbacks=*/true); }

  void MoveSlot(size_t index, SlotOwner from, SlotOwner to)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(queue_mutex_) {
    CHECK(slot_owner_[index] == from)
        << pipeline_.slot(index).path.str() << ": illegal owner transition "
        << ToString(slot_owner_[index]) << " -> " << ToString(to)
        << " (expected " << ToString(from) << ")";
    slot_owner_[index] = to;
  }

  std::optional<size_t> FindFreeSlotLocked() const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(queue_mutex_) {
    const std::vector<SlotOwner>::const_iterator it =
        std::ranges::find(slot_owner_, SlotOwner::kFree);
    if (it == slot_owner_.end()) {
      return std::nullopt;
    }
    return static_cast<size_t>(it - slot_owner_.begin());
  }

  void ReturnSlotLocked(size_t index, SlotOwner from)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(queue_mutex_) {
    const bool failed = pipeline_.slot(index).sync.HadError();
    MoveSlot(index, from, failed ? SlotOwner::kError : SlotOwner::kFree);
    if (failed) {
      fatal_ = true;
      LOG(ERROR) << pipeline_.slot(index).path.str()
                 << " entered error state: " << DebugDumpLocked();
    }
    free_cv_.Signal();
    if (!HasActiveWork()) {
      idle_cv_.SignalAll();
    }
  }

  void ReturnSlot(size_t index, SlotOwner from) {
    const absl::MutexLock lock(queue_mutex_);
    ReturnSlotLocked(index, from);
  }

  bool IsFatal() const {
    const absl::MutexLock lock(queue_mutex_);
    return fatal_;
  }

  void MarkFatal() {
    const absl::MutexLock lock(queue_mutex_);
    fatal_ = true;
    free_cv_.SignalAll();
    idle_cv_.SignalAll();
  }

  bool HasActiveWork() const ABSL_EXCLUSIVE_LOCKS_REQUIRED(queue_mutex_) {
    return std::ranges::any_of(slot_owner_, [](SlotOwner owner) -> bool {
      return owner == SlotOwner::kQueued || owner == SlotOwner::kWorker;
    });
  }

  std::string DebugDumpLocked() const
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(queue_mutex_) {
    std::string out = absl::StrCat(pipeline_.name(), " slots=[");
    for (size_t i = 0; i < slot_owner_.size(); i++) {
      if (i > 0) {
        absl::StrAppend(&out, ", ");
      }
      absl::StrAppend(&out, ToString(slot_owner_[i]), " ",
                      pipeline_.slot(i).sync.DebugString());
    }
    absl::StrAppend(&out, "]");
    return out;
  }

  std::string DebugDump() const {
    const absl::MutexLock lock(queue_mutex_);
    return DebugDumpLocked();
  }

  void StopAndDrain(bool discard_callbacks) {
    {
      const absl::MutexLock lock(queue_mutex_);
      CHECK(std::ranges::none_of(slot_owner_,
                                 [](SlotOwner owner) -> bool {
                                   return owner == SlotOwner::kProducer;
                                 }))
          << "StopAndDrain must not be called concurrently with "
             "EncodeFrameAsync: "
          << DebugDumpLocked();
      if (discard_callbacks) {
        discard_callbacks_ = true;
      }
      stopping_ = true;
      work_cv_.SignalAll();
      free_cv_.SignalAll();
      idle_cv_.SignalAll();
    }
    if (worker_.joinable()) {
      worker_.join();
    }

    // Wait with no timeout for any remaining in-flight GPU work (including
    // slots that previously timed out) before ~Impl() destroys pipeline_.
    // Drain() is a no-op when idle, and VK_ERROR_DEVICE_LOST also makes handle
    // destruction legal.
    constexpr uint64_t kInfiniteTimeout = std::numeric_limits<uint64_t>::max();
    const Result<void> control_drain =
        pipeline_.control_sync().Drain(kInfiniteTimeout);
    LOG_IF(ERROR, !control_drain.has_value())
        << pipeline_.control_sync().DebugString()
        << " teardown drain failed: " << control_drain.error();
    for (size_t i = 0; i < pipeline_.slot_count(); i++) {
      FrameSyncTracker& sync = pipeline_.slot(i).sync;
      const Result<void> drain = sync.Drain(kInfiniteTimeout);
      LOG_IF(ERROR, !drain.has_value())
          << sync.DebugString() << " teardown drain failed: " << drain.error();
    }
  }

  Result<void> Flush() {
    const absl::MutexLock lock(queue_mutex_);
    while (HasActiveWork() && !stopping_) {
      idle_cv_.Wait(&queue_mutex_);
    }
    CF_EXPECT(!stopping_, "Vulkan AV1 encode session is stopping");
    CF_EXPECT(!fatal_,
              "Vulkan AV1 encode session encountered a fatal GPU failure: "
                  << DebugDumpLocked());
    return {};
  }

  Result<void> ResetAndInitializeSession(VulkanRateControlState initial_rate) {
    CF_EXPECT(Flush());
    const ControlSerial control_serial = next_control_serial_;
    CF_EXPECT(pipeline_.RecordInit(initial_rate, control_serial));
    CF_EXPECT(pipeline_.SubmitInit(control_serial));
    next_control_serial_ = control_serial.Next();
    const Result<void> drain = pipeline_.control_sync().Drain(kFenceTimeoutNs);
    if (!drain.has_value()) {
      MarkFatal();
      LOG(ERROR) << pipeline_.name() << " " << absl::StrCat(control_serial)
                 << " init/reset GPU wait failed: " << drain.error() << " ("
                 << DebugDump() << ")";
      return drain;
    }

    pipeline_.ResetDpb();
    active_rate_ = initial_rate;
    needs_reset_ = false;
    return {};
  }

  Result<size_t> AcquireFreeSlot() {
    const absl::MutexLock lock(queue_mutex_);
    std::optional<size_t> slot_index;
    while (!(slot_index = FindFreeSlotLocked()).has_value() && !stopping_ &&
           !fatal_) {
      free_cv_.Wait(&queue_mutex_);
    }
    CF_EXPECT(!stopping_, "Vulkan AV1 encode session is stopping");
    CF_EXPECT(!fatal_,
              "Vulkan AV1 encode session encountered a fatal GPU failure: "
                  << DebugDumpLocked());
    CF_EXPECT(slot_index.has_value(), "No free frame slot available");
    MoveSlot(*slot_index, SlotOwner::kFree, SlotOwner::kProducer);
    return *slot_index;
  }

  Av1FramePlan PlanNextFrame(bool key_frame_requested,
                             VulkanRateControlState target_rate) const {
    const FrameSerial serial = next_frame_serial_;
    const bool key_frame = key_frame_requested ||
                           !pipeline_.config().inter_frames_supported ||
                           !pipeline_.HasReferenceFrame();
    const uint8_t order_hint =
        static_cast<uint8_t>(serial.value() % (1u << kAv1OrderHintBits));
    return Av1FramePlan{
        .serial = serial,
        .key_frame = key_frame,
        .order_hint = order_hint,
        .active_rate = active_rate_,
        .target_rate = target_rate,
    };
  }

  Result<void> EncodeFrameAsync(const VulkanAv1FrameInput& frame) {
    CF_EXPECT(
        !IsFatal(),
        "Vulkan AV1 encode session is in a fatal error state: " << DebugDump());

    bool key_frame_requested = frame.key_frame_requested;
    const VulkanRateControlState target_rate = {
        .bitrate_bps = frame.bitrate_bps,
        .framerate = frame.framerate,
    };

    if (force_reset_and_keyframe_.exchange(false, std::memory_order_acq_rel)) {
      needs_reset_ = true;
      key_frame_requested = true;
    }
    if (needs_reset_) {
      CF_EXPECT(ResetAndInitializeSession(target_rate));
      key_frame_requested = true;
    }

    const size_t slot_index = CF_EXPECT(AcquireFreeSlot());
    VulkanAv1FrameSlot& slot = pipeline_.slot(slot_index);

    Result<Av1FramePlan> submitted =
        SubmitSlot(slot_index, frame, key_frame_requested, target_rate);
    if (!submitted.has_value()) {
      // If Stage 1 (transfer) was submitted before Stage 2 (encode) failed,
      // drain and restore the slot before returning it to the free pool
      // (Drain() is a no-op if nothing was submitted).
      (void)slot.sync.Drain(kFenceTimeoutNs);
      ReturnSlot(slot_index, SlotOwner::kProducer);
      return std::move(submitted).error();
    }

    const Av1FramePlan plan = *submitted;
    {
      const absl::MutexLock lock(queue_mutex_);
      CHECK(!stopping_) << "StopAndDrain must not be called concurrently with "
                           "EncodeFrameAsync: "
                        << DebugDumpLocked();
      MoveSlot(slot_index, SlotOwner::kProducer, SlotOwner::kQueued);
      in_flight_.push_back(InFlightWork{
          .slot_index = slot_index,
          .plan = plan,
          .metadata = frame.metadata,
      });
      work_cv_.Signal();
    }
    return {};
  }

  Result<Av1FramePlan> SubmitSlot(size_t slot_index,
                                  const VulkanAv1FrameInput& frame,
                                  bool key_frame_requested,
                                  VulkanRateControlState target_rate) {
    VulkanAv1FrameSlot& slot = pipeline_.slot(slot_index);
    const Av1FramePlan plan = PlanNextFrame(key_frame_requested, target_rate);

    // Convert RGBA into cacheable host scratch first, then copy linearly into
    // write-combined staging memory to avoid scattered WC byte writes.
    CF_EXPECT(ConvertRgbaToNv12(frame, pipeline_.config(), slot.nv12_scratch));
    CF_EXPECT(slot.staging.WriteAndFlush(slot.nv12_scratch));

    // Record both stages before touching any GPU queue so any recording error
    // aborts cleanly without leaving partial work in flight.
    CF_EXPECT(pipeline_.RecordFrame(slot_index, plan));
    CF_EXPECT(pipeline_.SubmitFrame(slot_index, plan));

    // Commit session state only after the device accepted the encode submit.
    pipeline_.CommitDpb(plan.key_frame, plan.order_hint);
    active_rate_ = plan.target_rate;
    next_frame_serial_ = plan.serial.Next();
    return plan;
  }

  ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VulkanBitstreamRange>
  ReadBitstreamRange(const VulkanAv1FrameSlot& slot) const {
    // Use 32-bit query results (without VK_QUERY_RESULT_64_BIT): some drivers
    // (including NVIDIA) pack bitstream offset and bytes_written as 32-bit
    // values even when VK_QUERY_RESULT_64_BIT is requested. Reading into
    // uint32_t[3] and interpreting slot 2 as int32_t also avoids enum-range
    // UB on negative VkQueryResultStatusKHR values.
    std::array<uint32_t, 3> feedback = {};
    const vk::QueryResultFlags flags = vk::QueryResultFlagBits::eWithStatusKHR |
                                       vk::QueryResultFlagBits::eWait;
    CF_EXPECT(VkExpect(
        slot.query_pool.getResults(0, 1, sizeof(feedback), feedback.data(),
                                   sizeof(feedback), flags),
        "vkGetQueryPoolResults"));

    const uint64_t offset = feedback[0];
    const uint64_t bytes_written = feedback[1];
    const int32_t status = static_cast<int32_t>(feedback[2]);
    CF_EXPECT_EQ(status,
                 static_cast<int32_t>(VK_QUERY_RESULT_STATUS_COMPLETE_KHR),
                 "Encode query status: " << status);
    CF_EXPECT_GT(bytes_written, 0u, "Driver wrote an empty frame");
    CF_EXPECT_LE(offset, slot.output.size(),
                 "Driver reported offset beyond output buffer");
    CF_EXPECT_LE(
        bytes_written, slot.output.size() - offset,
        "Driver reported " << bytes_written << " bytes at offset " << offset);

    return VulkanBitstreamRange{
        .offset = static_cast<size_t>(offset),
        .size = static_cast<size_t>(bytes_written),
    };
  }

  void WorkerLoop() {
    while (true) {
      InFlightWork work;
      {
        const absl::MutexLock lock(queue_mutex_);
        while (in_flight_.empty() && !stopping_) {
          work_cv_.Wait(&queue_mutex_);
        }
        if (in_flight_.empty() && stopping_) {
          return;
        }
        work = in_flight_.front();
        in_flight_.pop_front();
        MoveSlot(work.slot_index, SlotOwner::kQueued, SlotOwner::kWorker);
      }

      ProcessCompletedSlot(work);
      ReturnSlot(work.slot_index, SlotOwner::kWorker);
    }
  }

  bool ShouldDiscardCallbacks() const {
    const absl::MutexLock lock(queue_mutex_);
    return discard_callbacks_;
  }

  void NotifyDropped(const VulkanAv1FrameMetadata& metadata) {
    if (!ShouldDiscardCallbacks() && callbacks_.on_dropped) {
      callbacks_.on_dropped(metadata);
    }
  }

  void ProcessCompletedSlot(const InFlightWork& work) {
    VulkanAv1FrameSlot& slot = pipeline_.slot(work.slot_index);

    // Always drain GPU work even if callbacks are being discarded during
    // teardown so GPU handles are idle before destruction.
    const Result<void> drain = slot.sync.Drain(kFenceTimeoutNs);
    if (!drain.has_value()) {
      // GPU wait timeout/error is fatal for this session: ReturnSlot moves
      // the slot to kError and flags fatal_, while StopAndDrain re-waits with
      // no timeout before destroying Vulkan handles.
      LOG(ERROR) << slot.path.str() << " " << absl::StrCat(work.plan.serial)
                 << " GPU wait failed: " << drain.error();
      drop_until_keyframe_ = true;
      NotifyDropped(work.metadata);
      return;
    }

    if (ShouldDiscardCallbacks()) {
      return;
    }

    // If a prior in-flight frame failed, drop dependent inter frames until the
    // recovery key frame arrives.
    if (drop_until_keyframe_) {
      if (!work.plan.key_frame) {
        NotifyDropped(work.metadata);
        return;
      }
      drop_until_keyframe_ = false;
    }

    const Result<VulkanBitstreamRange> range = ReadBitstreamRange(slot);
    if (!range.has_value()) {
      LOG(ERROR) << slot.path.str() << " " << absl::StrCat(work.plan.serial)
                 << " feedback readback failed: " << range.error();
      drop_until_keyframe_ = true;
      force_reset_and_keyframe_.store(true, std::memory_order_release);
      NotifyDropped(work.metadata);
      return;
    }

    const Result<std::span<const uint8_t>> payload =
        slot.output.InvalidateAndRead(range->offset, range->size);
    if (!payload.has_value()) {
      LOG(ERROR) << slot.path.str() << " " << absl::StrCat(work.plan.serial)
                 << " bitstream invalidate failed: " << payload.error();
      drop_until_keyframe_ = true;
      force_reset_and_keyframe_.store(true, std::memory_order_release);
      NotifyDropped(work.metadata);
      return;
    }

    // Prepend the sequence header ahead of every key frame so each key frame is
    // self-contained.
    const std::vector<uint8_t>& sequence_header = pipeline_.sequence_header();
    VulkanAv1EncodedFrame encoded = {
        .key_frame = work.plan.key_frame,
        .metadata = work.metadata,
    };
    encoded.bitstream.reserve(
        (work.plan.key_frame ? sequence_header.size() : 0) + payload->size());
    if (work.plan.key_frame) {
      encoded.bitstream.insert(encoded.bitstream.end(), sequence_header.begin(),
                               sequence_header.end());
    }
    encoded.bitstream.insert(encoded.bitstream.end(), payload->begin(),
                             payload->end());

    if (!ShouldDiscardCallbacks() && callbacks_.on_encoded) {
      callbacks_.on_encoded(std::move(encoded));
    }
  }

  // Strictly top-down declaration order (destroyed bottom-to-top):
  // worker_ (stopped & joined in ~Impl) -> pipeline_ (owns device_).
  VulkanAv1Pipeline pipeline_;

  // Producer-thread-only state.
  FrameSerial next_frame_serial_;
  ControlSerial next_control_serial_;
  VulkanRateControlState active_rate_;
  bool needs_reset_ = true;

  // Cross-thread slot handoff state.
  mutable absl::Mutex queue_mutex_;
  absl::CondVar free_cv_;
  absl::CondVar work_cv_;
  absl::CondVar idle_cv_;
  std::vector<SlotOwner> slot_owner_ ABSL_GUARDED_BY(queue_mutex_);
  std::deque<InFlightWork> in_flight_ ABSL_GUARDED_BY(queue_mutex_);
  bool stopping_ ABSL_GUARDED_BY(queue_mutex_) = false;
  bool discard_callbacks_ ABSL_GUARDED_BY(queue_mutex_) = false;
  bool fatal_ ABSL_GUARDED_BY(queue_mutex_) = false;

  std::atomic<bool> force_reset_and_keyframe_{false};

  // Worker-thread state.
  const VulkanAv1SessionCallbacks callbacks_;
  bool drop_until_keyframe_ = false;

  std::thread worker_;
};

Result<std::unique_ptr<VulkanAv1EncodeSession>> VulkanAv1EncodeSession::Create(
    uint32_t width, uint32_t height, const VulkanAv1EncodeOptions& options,
    VulkanAv1SessionCallbacks callbacks) {
  std::shared_ptr<VulkanVideoDevice> device =
      CF_EXPECT(VulkanVideoDevice::Get());
  const VulkanAv1EncodeConfig config = CF_EXPECT(ResolveVulkanAv1EncodeConfig(
      device->av1_capabilities(), width, height, options));
  VulkanAv1Pipeline pipeline =
      CF_EXPECT(VulkanAv1Pipeline::Create(std::move(device), config));

  LOG(INFO) << "Vulkan AV1 encoder initialized (" << pipeline.name()
            << "): " << config.width << "x" << config.height << " coded as "
            << config.coded_extent.width << "x" << config.coded_extent.height
            << ", rate_control="
            << RateControlModeName(config.rate_control_mode)
            << ", quality_level=" << config.quality_level
            << ", tiles=" << config.tile_cols << "x" << config.tile_rows
            << ", sb=" << (config.use_128x128_superblock ? 128 : 64)
            << ", slots=" << config.in_flight_slots << ", sync="
            << (config.use_timeline_semaphore ? "timeline" : "binary")
            << (config.inter_frames_supported ? "" : ", intra only");

  std::unique_ptr<Impl> impl =
      std::make_unique<Impl>(std::move(pipeline), std::move(callbacks));
  return std::unique_ptr<VulkanAv1EncodeSession>(
      new VulkanAv1EncodeSession(std::move(impl)));
}

VulkanAv1EncodeSession::VulkanAv1EncodeSession(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

VulkanAv1EncodeSession::~VulkanAv1EncodeSession() = default;

Result<void> VulkanAv1EncodeSession::EncodeFrameAsync(
    const VulkanAv1FrameInput& frame) {
  return impl_->EncodeFrameAsync(frame);
}

Result<void> VulkanAv1EncodeSession::Flush() { return impl_->Flush(); }

void VulkanAv1EncodeSession::StopAndDrain(bool discard_callbacks) {
  impl_->StopAndDrain(discard_callbacks);
}

}  // namespace cuttlefish
