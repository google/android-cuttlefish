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

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "cuttlefish/host/libs/audio_connector/shm_layout.h"

namespace cuttlefish {
namespace {

template <typename SampleT>
void ApplySignedVolume(uint8_t* data, size_t size_bytes, double volume) {
  if (volume <= 0.0) {
    const size_t aligned_bytes =
        (size_bytes / sizeof(SampleT)) * sizeof(SampleT);
    std::memset(data, 0, aligned_bytes);
    return;
  }
  for (size_t offset = 0; offset + sizeof(SampleT) <= size_bytes;
       offset += sizeof(SampleT)) {
    SampleT sample = 0;
    std::memcpy(&sample, &data[offset], sizeof(SampleT));
    sample = static_cast<SampleT>(static_cast<double>(sample) * volume);
    std::memcpy(&data[offset], &sample, sizeof(SampleT));
  }
}

}  // namespace

void ApplyPcmVolume(uint8_t format, uint8_t* data, size_t size_bytes,
                    double volume) {
  switch (static_cast<AudioStreamFormat>(format)) {
    case AudioStreamFormat::VIRTIO_SND_PCM_FMT_S8:
      ApplySignedVolume<int8_t>(data, size_bytes, volume);
      break;
    case AudioStreamFormat::VIRTIO_SND_PCM_FMT_S16:
      ApplySignedVolume<int16_t>(data, size_bytes, volume);
      break;
    case AudioStreamFormat::VIRTIO_SND_PCM_FMT_S24:
    case AudioStreamFormat::VIRTIO_SND_PCM_FMT_S32:
      // VIRTIO_SND_PCM_FMT_S24 is stored in a sign-extended 32-bit container.
      ApplySignedVolume<int32_t>(data, size_bytes, volume);
      break;
    default:
      break;
  }
}

}  // namespace cuttlefish
