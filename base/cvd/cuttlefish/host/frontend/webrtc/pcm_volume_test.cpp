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

#include "cuttlefish/host/frontend/webrtc/pcm_volume.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "cuttlefish/host/libs/audio_connector/shm_layout.h"

namespace cuttlefish {
namespace {

TEST(PcmVolumeTest, ScalesSignedFormatsPreservingSign) {
  std::vector<int8_t> s8 = {-100, 100};
  ApplyPcmVolume(static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S8),
                 reinterpret_cast<uint8_t*>(s8.data()), s8.size(), 0.5);
  EXPECT_EQ(s8, (std::vector<int8_t>{-50, 50}));

  std::vector<int16_t> s16 = {-10000, 10000};
  ApplyPcmVolume(
      static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16),
      reinterpret_cast<uint8_t*>(s16.data()), s16.size() * sizeof(int16_t),
      0.5);
  EXPECT_EQ(s16, (std::vector<int16_t>{-5000, 5000}));

  std::vector<int32_t> s32 = {-1000000, 1000000};
  ApplyPcmVolume(
      static_cast<uint8_t>(AudioStreamFormat::VIRTIO_SND_PCM_FMT_S32),
      reinterpret_cast<uint8_t*>(s32.data()), s32.size() * sizeof(int32_t),
      0.25);
  EXPECT_EQ(s32, (std::vector<int32_t>{-250000, 250000}));
}

}  // namespace
}  // namespace cuttlefish
