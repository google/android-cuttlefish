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

#include <chrono>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

constexpr size_t kBytesPerPixel = 4;
constexpr int32_t kTestBitrateBps = 2'000'000;
constexpr uint32_t kTestFramerate = 30;
constexpr std::chrono::seconds kFrameWaitTimeout(10);

using EncodedFrameFuture = std::shared_future<Result<VulkanAv1EncodedFrame>>;

class AsyncFrameCollector {
 public:
  VulkanAv1SessionCallbacks Callbacks() {
    return VulkanAv1SessionCallbacks{
        .on_encoded =
            [this](VulkanAv1EncodedFrame frame) {
              FulfillNext(std::move(frame));
            },
        .on_dropped =
            [this](const VulkanAv1FrameMetadata& metadata) {
              FulfillNext(CF_ERR(
                  "Frame dropped: rtp_timestamp=" << metadata.rtp_timestamp));
            },
    };
  }

  EncodedFrameFuture ExpectFrame() {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::promise<Result<VulkanAv1EncodedFrame>> promise;
    EncodedFrameFuture future = promise.get_future().share();
    pending_.push_back(std::move(promise));
    return future;
  }

  void CancelLastExpected() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_.empty()) {
      pending_.pop_back();
    }
  }

  size_t unexpected_count() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return unexpected_count_;
  }

 private:
  void FulfillNext(Result<VulkanAv1EncodedFrame> result) {
    std::promise<Result<VulkanAv1EncodedFrame>> promise;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      if (pending_.empty()) {
        unexpected_count_++;
        return;
      }
      promise = std::move(pending_.front());
      pending_.pop_front();
    }
    promise.set_value(std::move(result));
  }

  mutable std::mutex mutex_;
  std::deque<std::promise<Result<VulkanAv1EncodedFrame>>> pending_;
  size_t unexpected_count_ = 0;
};

Result<VulkanAv1EncodedFrame> AwaitFrame(const EncodedFrameFuture& future) {
  CF_EXPECT(future.wait_for(kFrameWaitTimeout) == std::future_status::ready,
            "Timed out waiting for encoded frame callback");
  const Result<VulkanAv1EncodedFrame>& result = future.get();
  if (!result.has_value()) {
    return CF_ERR(result.error());
  }
  return *result;
}

std::vector<uint8_t> MakeTestRgbaPixels(uint32_t width, uint32_t height,
                                        uint32_t stride_pixels,
                                        uint32_t frame_index) {
  std::vector<uint8_t> pixels(static_cast<size_t>(stride_pixels) * height *
                              kBytesPerPixel);
  for (uint32_t y = 0; y < height; y++) {
    for (uint32_t x = 0; x < width; x++) {
      const size_t offset =
          (static_cast<size_t>(y) * stride_pixels + x) * kBytesPerPixel;
      pixels[offset + 0] = static_cast<uint8_t>((x + frame_index * 7) & 0xff);
      pixels[offset + 1] = static_cast<uint8_t>((y + frame_index * 11) & 0xff);
      pixels[offset + 2] =
          static_cast<uint8_t>(((x + y) / 2 + frame_index * 5) & 0xff);
      pixels[offset + 3] = 0xff;
    }
  }
  return pixels;
}

void RunPipelinedSequence(uint32_t width, uint32_t height, uint32_t drm_format,
                          VulkanFrameSyncMode sync_mode,
                          VulkanImageConversionMode conversion_mode =
                              VulkanImageConversionMode::kAuto,
                          uint32_t extra_stride_pixels = 0) {
  if (!IsVulkanAv1EncodeSupported()) {
    GTEST_SKIP() << "No Vulkan AV1 encode device";
  }

  // Declare collector before session so session stops and joins its worker
  // thread before collector is destroyed.
  AsyncFrameCollector collector;
  const VulkanAv1EncodeOptions options = {
      .virtual_buffer_size_ms = 200,
      .initial_virtual_buffer_size_ms = 200,
      .quality_level = 3,
      .sync_mode = sync_mode,
      .image_conversion_mode = conversion_mode,
      .in_flight_slots = 2,
  };
  Result<std::unique_ptr<VulkanAv1EncodeSession>> session =
      VulkanAv1EncodeSession::Create(width, height, options,
                                     collector.Callbacks());
  ASSERT_THAT(session, IsOk());

  constexpr uint32_t kFrameCount = 6;
  constexpr uint32_t kForcedKeyFrameIndex = 4;
  const uint32_t stride_pixels = width + extra_stride_pixels;

  std::vector<EncodedFrameFuture> futures;
  futures.reserve(kFrameCount);
  for (uint32_t i = 0; i < kFrameCount; i++) {
    const std::vector<uint8_t> pixels =
        MakeTestRgbaPixels(width, height, stride_pixels, i);
    const VulkanAv1FrameInput input = {
        .pixels = pixels,
        .source_stride_pixels = stride_pixels,
        .drm_format = drm_format,
        .key_frame_requested = (i == 0 || i == kForcedKeyFrameIndex),
        .bitrate_bps = kTestBitrateBps,
        .framerate = kTestFramerate,
        .metadata =
            {
                .rtp_timestamp = i * 3000,
                .ntp_time_ms = static_cast<int64_t>(1000 + i * 33),
                .capture_time_ms = static_cast<int64_t>(2000 + i * 33),
                .width = width,
                .height = height,
                .rotation = static_cast<int>(i % 4),
            },
    };
    const EncodedFrameFuture future = collector.ExpectFrame();
    const Result<void> submit = (*session)->EncodeFrameAsync(input);
    if (!submit.has_value()) {
      collector.CancelLastExpected();
    }
    ASSERT_THAT(submit, IsOk()) << "frame " << i;
    futures.push_back(future);
  }

  for (uint32_t i = 0; i < kFrameCount; i++) {
    const Result<VulkanAv1EncodedFrame> encoded = AwaitFrame(futures[i]);
    ASSERT_THAT(encoded, IsOk()) << "frame " << i;
    EXPECT_FALSE(encoded->bitstream.empty()) << "frame " << i;
    if (i == 0 || i == kForcedKeyFrameIndex) {
      EXPECT_TRUE(encoded->key_frame) << "frame " << i;
    }
    EXPECT_EQ(encoded->metadata.rtp_timestamp, i * 3000) << "frame " << i;
    EXPECT_EQ(encoded->metadata.ntp_time_ms,
              static_cast<int64_t>(1000 + i * 33))
        << "frame " << i;
    EXPECT_EQ(encoded->metadata.capture_time_ms,
              static_cast<int64_t>(2000 + i * 33))
        << "frame " << i;
    EXPECT_EQ(encoded->metadata.width, width) << "frame " << i;
    EXPECT_EQ(encoded->metadata.height, height) << "frame " << i;
    EXPECT_EQ(encoded->metadata.rotation, static_cast<int>(i % 4))
        << "frame " << i;
  }

  EXPECT_EQ(collector.unexpected_count(), 0u);
  EXPECT_THAT((*session)->Flush(), IsOk());
}

TEST(VulkanAv1EncodeSessionTest, EncodesPipelinedSequenceBinarySync) {
  RunPipelinedSequence(640, 480, DRM_FORMAT_ABGR8888,
                       VulkanFrameSyncMode::kBinary);
}

TEST(VulkanAv1EncodeSessionTest, EncodesPipelinedSequenceAutoSync) {
  RunPipelinedSequence(640, 480, DRM_FORMAT_ABGR8888,
                       VulkanFrameSyncMode::kAuto);
}

TEST(VulkanAv1EncodeSessionTest, EncodesPaddedAndBgraFrames) {
  RunPipelinedSequence(640, 360, DRM_FORMAT_ARGB8888,
                       VulkanFrameSyncMode::kAuto,
                       VulkanImageConversionMode::kAuto,
                       /*extra_stride_pixels=*/64);
}

TEST(VulkanAv1EncodeSessionTest, EncodesOddDimensionFrames) {
  RunPipelinedSequence(641, 361, DRM_FORMAT_ABGR8888,
                       VulkanFrameSyncMode::kAuto);
}

TEST(VulkanAv1EncodeSessionTest, EncodesPipelinedSequenceCpuConversion) {
  RunPipelinedSequence(640, 480, DRM_FORMAT_ABGR8888,
                       VulkanFrameSyncMode::kAuto,
                       VulkanImageConversionMode::kCpu);
}

TEST(VulkanAv1EncodeSessionTest, ForcesPeriodicKeyFrameAfterMaxInterFrames) {
  if (!IsVulkanAv1EncodeSupported()) {
    GTEST_SKIP() << "No Vulkan AV1 encode device";
  }

  constexpr uint32_t kWidth = 320;
  constexpr uint32_t kHeight = 240;
  constexpr uint32_t kFrameCount =
      static_cast<uint32_t>(kVulkanAv1MaxAnchoredInterFrames) + 2;

  const Result<std::shared_ptr<VulkanVideoDevice>> device =
      VulkanVideoDevice::Get();
  ASSERT_THAT(device, IsOk());
  const Result<VulkanAv1EncodeConfig> config = ResolveVulkanAv1EncodeConfig(
      (*device)->av1_capabilities(), kWidth, kHeight, VulkanAv1EncodeOptions{});
  ASSERT_THAT(config, IsOk());
  if (!config->inter_frames_supported) {
    GTEST_SKIP() << "Device only supports intra frames";
  }

  AsyncFrameCollector collector;
  Result<std::unique_ptr<VulkanAv1EncodeSession>> session =
      VulkanAv1EncodeSession::Create(kWidth, kHeight, VulkanAv1EncodeOptions{},
                                     collector.Callbacks());
  ASSERT_THAT(session, IsOk());

  const std::vector<uint8_t> pixels =
      MakeTestRgbaPixels(kWidth, kHeight, kWidth, 0);
  std::vector<EncodedFrameFuture> futures;
  futures.reserve(kFrameCount);
  for (uint32_t i = 0; i < kFrameCount; i++) {
    const VulkanAv1FrameInput input = {
        .pixels = pixels,
        .source_stride_pixels = kWidth,
        .drm_format = DRM_FORMAT_ABGR8888,
        .key_frame_requested = false,
        .bitrate_bps = kTestBitrateBps,
        .framerate = kTestFramerate,
        .metadata = {.rtp_timestamp = i * 3000,
                     .width = kWidth,
                     .height = kHeight},
    };
    const EncodedFrameFuture future = collector.ExpectFrame();
    const Result<void> submit = (*session)->EncodeFrameAsync(input);
    if (!submit.has_value()) {
      collector.CancelLastExpected();
    }
    ASSERT_THAT(submit, IsOk()) << "frame " << i;
    futures.push_back(future);
  }

  for (uint32_t i = 0; i < kFrameCount; i++) {
    const Result<VulkanAv1EncodedFrame> encoded = AwaitFrame(futures[i]);
    ASSERT_THAT(encoded, IsOk()) << "frame " << i;
    EXPECT_FALSE(encoded->bitstream.empty()) << "frame " << i;
    if (i == 0) {
      EXPECT_TRUE(encoded->key_frame) << "frame " << i;
    } else if (i <= kVulkanAv1MaxAnchoredInterFrames) {
      EXPECT_FALSE(encoded->key_frame) << "frame " << i;
    } else {
      EXPECT_EQ(encoded->key_frame, config->anchor_dpb_on_keyframe)
          << "frame " << i;
    }
  }
  EXPECT_THAT((*session)->Flush(), IsOk());
}

TEST(VulkanAv1EncodeSessionTest, RejectsInvalidInputWithoutInvokingCallbacks) {
  if (!IsVulkanAv1EncodeSupported()) {
    GTEST_SKIP() << "No Vulkan AV1 encode device";
  }

  constexpr uint32_t kWidth = 640;
  constexpr uint32_t kHeight = 480;

  AsyncFrameCollector collector;
  Result<std::unique_ptr<VulkanAv1EncodeSession>> session =
      VulkanAv1EncodeSession::Create(kWidth, kHeight, VulkanAv1EncodeOptions{},
                                     collector.Callbacks());
  ASSERT_THAT(session, IsOk());

  const std::vector<uint8_t> valid_pixels =
      MakeTestRgbaPixels(kWidth, kHeight, kWidth, 0);

  // Unsupported DRM fourcc format.
  EXPECT_THAT((*session)->EncodeFrameAsync(VulkanAv1FrameInput{
                  .pixels = valid_pixels,
                  .source_stride_pixels = kWidth,
                  .drm_format = DRM_FORMAT_RGB565,
                  .bitrate_bps = kTestBitrateBps,
                  .framerate = kTestFramerate,
              }),
              IsError());

  // Undersized pixel buffer.
  EXPECT_THAT(
      (*session)->EncodeFrameAsync(VulkanAv1FrameInput{
          .pixels = std::span<const uint8_t>(valid_pixels).subspan(0, 16),
          .source_stride_pixels = kWidth,
          .drm_format = DRM_FORMAT_ABGR8888,
          .bitrate_bps = kTestBitrateBps,
          .framerate = kTestFramerate,
      }),
      IsError());

  // Source stride smaller than visible width.
  EXPECT_THAT((*session)->EncodeFrameAsync(VulkanAv1FrameInput{
                  .pixels = valid_pixels,
                  .source_stride_pixels = kWidth - 1,
                  .drm_format = DRM_FORMAT_ABGR8888,
                  .bitrate_bps = kTestBitrateBps,
                  .framerate = kTestFramerate,
              }),
              IsError());

  EXPECT_EQ(collector.unexpected_count(), 0u);

  // Session remains usable for subsequent valid frames.
  const EncodedFrameFuture future = collector.ExpectFrame();
  ASSERT_THAT((*session)->EncodeFrameAsync(VulkanAv1FrameInput{
                  .pixels = valid_pixels,
                  .source_stride_pixels = kWidth,
                  .drm_format = DRM_FORMAT_ABGR8888,
                  .key_frame_requested = true,
                  .bitrate_bps = kTestBitrateBps,
                  .framerate = kTestFramerate,
                  .metadata =
                      {
                          .rtp_timestamp = 42,
                          .width = kWidth,
                          .height = kHeight,
                      },
              }),
              IsOk());

  const Result<VulkanAv1EncodedFrame> encoded = AwaitFrame(future);
  ASSERT_THAT(encoded, IsOk());
  EXPECT_TRUE(encoded->key_frame);
  EXPECT_FALSE(encoded->bitstream.empty());
  EXPECT_EQ(encoded->metadata.rtp_timestamp, 42u);
  EXPECT_EQ(collector.unexpected_count(), 0u);
}

}  // namespace
}  // namespace cuttlefish
