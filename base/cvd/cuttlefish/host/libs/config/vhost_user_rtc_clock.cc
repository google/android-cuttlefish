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

#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"

#include <ostream>
#include <string_view>

#include "absl/strings/string_view.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

std::ostream& operator<<(std::ostream& out, const VhostUserRtcClock clock) {
  return out << format_as(clock);
}

Result<VhostUserRtcClock> ParseVhostUserRtcClock(const absl::string_view str) {
  if (str == "host_utc") {
    return VhostUserRtcClock::kHostUtc;
  } else if (str == "host_tai") {
    return VhostUserRtcClock::kHostTai;
  } else if (str == "host_monotonic") {
    return VhostUserRtcClock::kHostMonotonic;
  } else {
    return CF_ERRF(
        "Unsupported vhost-user RTC clock '{}' (expected one of: host_utc, "
        "host_tai, host_monotonic)",
        str);
  }
}

std::string_view format_as(const VhostUserRtcClock clock) {
  switch (clock) {
    case VhostUserRtcClock::kHostUtc:
      return "host_utc";
    case VhostUserRtcClock::kHostTai:
      return "host_tai";
    case VhostUserRtcClock::kHostMonotonic:
      return "host_monotonic";
  }
}

}  // namespace cuttlefish
