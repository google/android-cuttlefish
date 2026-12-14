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

#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_time_keeping_configs.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_join.h"

#include "cuttlefish/host/commands/cvd/cli/parser/cf_configs_common.h"
#include "cuttlefish/host/commands/cvd/cli/parser/load_config.pb.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

using cvd::config::EnvironmentSpecification;
using cvd::config::Instance;

bool HostUtc(const Instance& instance) {
  return instance.time_keeping().available_clocks().host_utc();
}

bool HostTai(const Instance& instance) {
  return instance.time_keeping().available_clocks().host_tai();
}

bool HostMonotonic(const Instance& instance) {
  return instance.time_keeping().available_clocks().host_monotonic();
}

bool Alarm(const Instance& instance) { return instance.time_keeping().alarm(); }

std::string AvailableClocks(const Instance& instance) {
  std::vector<std::string_view> clocks;
  if (HostUtc(instance)) {
    clocks.emplace_back(format_as(VhostUserRtcClock::kHostUtc));
  }
  if (HostTai(instance)) {
    clocks.emplace_back(format_as(VhostUserRtcClock::kHostTai));
  }
  if (HostMonotonic(instance)) {
    clocks.emplace_back(format_as(VhostUserRtcClock::kHostMonotonic));
  }
  return absl::StrJoin(clocks, ":");
}

}  // namespace

Result<std::vector<std::string>> GenerateTimeKeepingFlags(
    const EnvironmentSpecification& cfg) {
  bool any_clocks = false;
  bool any_alarm = false;

  for (int i = 0; i < cfg.instances().size(); ++i) {
    const Instance& instance = cfg.instances(i);
    const bool has_clock =
        HostUtc(instance) || HostTai(instance) || HostMonotonic(instance);
    const bool alarm = Alarm(instance);
    CF_EXPECTF(has_clock || !alarm,
               "Instance {} must enable at least one clock in "
               "time_keeping.available_clocks before setting "
               "time_keeping.alarm=true",
               i);
    any_clocks |= has_clock;
    any_alarm |= alarm;
  }

  std::vector<std::string> flags;
  if (any_clocks) {
    flags.emplace_back(GenerateInstanceFlag("vhost_user_rtc_available_clocks",
                                            cfg, AvailableClocks));
  }
  if (any_alarm) {
    flags.emplace_back(
        GenerateInstanceFlag("vhost_user_rtc_alarm", cfg, Alarm));
  }
  return flags;
}

}  // namespace cuttlefish
