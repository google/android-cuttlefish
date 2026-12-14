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

#include <ostream>
#include <string_view>

#include "absl/strings/string_view.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

enum class VhostUserRtcClock {
  kHostUtc,
  kHostTai,
  kHostMonotonic,
};

std::ostream& operator<<(std::ostream&, VhostUserRtcClock);
Result<VhostUserRtcClock> ParseVhostUserRtcClock(absl::string_view);

// For libfmt
std::string_view format_as(VhostUserRtcClock);

template <typename Sink>
void AbslStringify(Sink& sink, const VhostUserRtcClock clock) {
  sink.Append(format_as(clock));
}

}  // namespace cuttlefish
