/*
 * Copyright (C) 2025 The Android Open Source Project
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
#include "cuttlefish/host/commands/assemble_cvd/flags/use_cvdalloc.h"

#include <stddef.h>

#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/defaults/defaults.h"
#include "cuttlefish/result/result.h"

DEFINE_string(use_cvdalloc, "unset", "Acquire static resources with cvdalloc.");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "use_cvdalloc";

// TODO(b/488427106): Expand or remove this allowlist once non-phone guest
// images (e.g. automotive VHAL/minradio and SDV Ethernet) stop hardcoding
// legacy static host IPs.
bool CvdallocDefaultAllowed(DeviceType device_type) {
  switch (device_type) {
    case DeviceType::Phone:
      return true;
    default:
      return false;
  }
}

}  // namespace

Result<UseCvdallocFlag> UseCvdallocFlag::FromGlobalGflags(
    const Defaults& defaults, const std::vector<GuestConfig>& guest_configs) {
  const auto flag_info = gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  const bool flag_default = defaults.BoolValue(kFlagName).value_or(false);
  FromGflags<bool> result =
      CF_EXPECT(BoolFromGlobalGflags(flag_info, kFlagName, flag_default));

  if (guest_configs.size() > result.values.size()) {
    result.values.resize(guest_configs.size(), result.values[0]);
    result.is_default_values.resize(guest_configs.size(),
                                    result.is_default_values[0]);
  }
  for (size_t i = 0; i < guest_configs.size(); ++i) {
    if (result.values[i] && result.is_default_values[i] &&
        !CvdallocDefaultAllowed(guest_configs[i].device_type)) {
      VLOG(0) << "Disabling default cvdalloc for instance index " << i
              << " (device_type=" << guest_configs[i].device_type
              << "); pass --use_cvdalloc=true to override.";
      result.values[i] = false;
    }
  }

  return UseCvdallocFlag(std::move(result.values), result.is_default,
                         std::move(result.is_default_values));
}

UseCvdallocFlag::UseCvdallocFlag(std::vector<bool> flag_values, bool is_default,
                                 std::vector<bool> is_default_values)
    : FlagBase<bool>(std::move(flag_values), is_default,
                     std::move(is_default_values)) {}

}  // namespace cuttlefish
