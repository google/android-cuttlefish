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

#include "cuttlefish/host/libs/config/guest_renderengine_backend.h"

#include <ostream>
#include <string>

#include "absl/strings/match.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

std::ostream& operator<<(std::ostream& out, GuestRenderEngineBackend backend) {
  return out << ToString(backend);
}

std::string ToString(GuestRenderEngineBackend backend) {
  switch (backend) {
    case GuestRenderEngineBackend::kUnknown:
      return "unknown";
    case GuestRenderEngineBackend::kSkiaGlThreaded:
      return "skiaglthreaded";
    case GuestRenderEngineBackend::kSkiaVkThreaded:
      return "skiavkthreaded";
  }
  return "unknown";
}

Result<GuestRenderEngineBackend> ParseGuestRenderEngineBackend(
    absl::string_view str) {
  if (absl::EqualsIgnoreCase(str, "unknown")) {
    return GuestRenderEngineBackend::kUnknown;
  } else if (absl::EqualsIgnoreCase(str, "skiaglthreaded")) {
    return GuestRenderEngineBackend::kSkiaGlThreaded;
  } else if (absl::EqualsIgnoreCase(str, "skiavkthreaded")) {
    return GuestRenderEngineBackend::kSkiaVkThreaded;
  } else {
    return CF_ERRF("\"{}\" is not a valid RenderEngine backend.", str);
  }
}

}  // namespace cuttlefish
