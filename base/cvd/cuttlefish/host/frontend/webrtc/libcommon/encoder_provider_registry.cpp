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

#include "cuttlefish/host/frontend/webrtc/libcommon/encoder_provider_registry.h"

#include "absl/log/log.h"

namespace cuttlefish {
namespace webrtc_streaming {

EncoderProviderRegistry& EncoderProviderRegistry::Get() {
  static EncoderProviderRegistry instance;
  return instance;
}

void EncoderProviderRegistry::Register(
    std::unique_ptr<EncoderProvider> provider) {
  std::lock_guard<std::mutex> lock(mutex_);
  providers_.push_back(std::move(provider));
}

std::vector<EncoderProvider*> EncoderProviderRegistry::GetProviders() const {
  std::vector<EncoderProvider*> snapshot;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot.reserve(providers_.size());
    for (const auto& provider : providers_) {
      snapshot.push_back(provider.get());
    }
  }
  // Probe availability and sort outside the lock (and after main(), never
  // during pre-main static initialization).
  std::vector<EncoderProvider*> available;
  available.reserve(snapshot.size());
  for (EncoderProvider* provider : snapshot) {
    if (provider->IsAvailable()) {
      available.push_back(provider);
    } else {
      VLOG(1) << "Encoder provider " << provider->GetName() << " not available";
    }
  }
  std::sort(available.begin(), available.end(),
            [](const EncoderProvider* a, const EncoderProvider* b) {
              return *a < *b;
            });
  return available;
}

}  // namespace webrtc_streaming
}  // namespace cuttlefish
