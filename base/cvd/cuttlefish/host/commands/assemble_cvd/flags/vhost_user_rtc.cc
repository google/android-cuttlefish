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

#include "cuttlefish/host/commands/assemble_cvd/flags/vhost_user_rtc.h"

#include <stddef.h>

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "gflags/gflags.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/result/result.h"

DEFINE_string(
    vhost_user_rtc_available_clocks, "",
    "A colon separated list of host clocks to offer via vhost-user RTC "
    "(crosvm only). Supported values: host_utc, host_tai, host_monotonic. "
    "For example \"--vhost_user_rtc_available_clocks=host_utc:host_tai:"
    "host_monotonic\"");
DEFINE_string(vhost_user_rtc_alarm, "unset",
              "Offer VIRTIO_RTC_F_ALARM capability via vhost-user RTC "
              "(requires at least one clock in "
              "--vhost_user_rtc_available_clocks; crosvm only)");

namespace cuttlefish {
namespace {

constexpr char kAvailableClocksFlagName[] = "vhost_user_rtc_available_clocks";
constexpr char kAlarmFlagName[] = "vhost_user_rtc_alarm";

Result<std::set<VhostUserRtcClock>> ParseAvailableClocks(
    const std::string& raw_value, const size_t instance_index) {
  if (raw_value.empty()) {
    return {};
  }
  std::set<VhostUserRtcClock> clocks;
  for (const absl::string_view token : absl::StrSplit(raw_value, ':')) {
    const VhostUserRtcClock clock =
        CF_EXPECTF(ParseVhostUserRtcClock(token),
                   "Instance {} has invalid clock '{}' in "
                   "--vhost_user_rtc_available_clocks",
                   instance_index, token);
    CF_EXPECTF(clocks.insert(clock).second,
               "Instance {} specifies duplicate clock '{}' in "
               "--vhost_user_rtc_available_clocks",
               instance_index, clock);
  }
  return clocks;
}

template <typename T>
T ValueForIndex(const std::vector<T>& values, const size_t index) {
  return index < values.size() ? values[index] : values[0];
}

}  // namespace

Result<VhostUserRtcFlag> VhostUserRtcFlag::FromGlobalGflags(
    const VmManagerFlag& vm_manager) {
  const gflags::CommandLineFlagInfo clocks_info =
      gflags::GetCommandLineFlagInfoOrDie(kAvailableClocksFlagName);
  const FromGflags<std::string> raw_clocks =
      CF_EXPECT(StringFromGlobalGflags(clocks_info, kAvailableClocksFlagName));
  CF_EXPECT(!raw_clocks.values.empty());

  const gflags::CommandLineFlagInfo alarm_info =
      gflags::GetCommandLineFlagInfoOrDie(kAlarmFlagName);
  const FromGflags<bool> alarm =
      CF_EXPECT(BoolFromGlobalGflags(alarm_info, kAlarmFlagName, false));
  CF_EXPECT(!alarm.values.empty());

  const size_t count = std::max(raw_clocks.values.size(), alarm.values.size());
  std::vector<Options> values;
  values.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    std::set<VhostUserRtcClock> available_clocks =
        CF_EXPECT(ParseAvailableClocks(ValueForIndex(raw_clocks.values, i), i));
    const bool offer_alarm = ValueForIndex(alarm.values, i);
    CF_EXPECTF(!available_clocks.empty() || !offer_alarm,
               "Instance {} must enable at least one clock in "
               "--vhost_user_rtc_available_clocks before setting "
               "--vhost_user_rtc_alarm=true",
               i);
    if (!available_clocks.empty()) {
      CF_EXPECT(VmManagerIsCrosvm(vm_manager),
                "vhost_user_rtc is only supported on crosvm");
#ifndef __linux__
      return CF_ERR("vhost_user_rtc is only supported on Linux");
#endif
    }
    values.push_back(Options{
        .available_clocks = std::move(available_clocks),
        .alarm = offer_alarm,
    });
  }
  return VhostUserRtcFlag(std::move(values));
}

VhostUserRtcFlag::Options VhostUserRtcFlag::ForIndex(const size_t index) const {
  return ValueForIndex(values_, index);
}

VhostUserRtcFlag::VhostUserRtcFlag(std::vector<Options> values)
    : values_(std::move(values)) {}

}  // namespace cuttlefish
