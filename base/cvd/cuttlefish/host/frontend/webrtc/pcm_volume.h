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

#include <cstddef>
#include <cstdint>

namespace cuttlefish {

// Scales signed linear PCM samples advertised by virtio-snd (S8, S16, S24 in a
// sign-extended 32-bit container, and S32) in-place by `volume` using
// alignment-safe memcpy. Unsupported formats are left unmodified.
void ApplyPcmVolume(uint8_t format, uint8_t* data, size_t size_bytes,
                    double volume);

}  // namespace cuttlefish
