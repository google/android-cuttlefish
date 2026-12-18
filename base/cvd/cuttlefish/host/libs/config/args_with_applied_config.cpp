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

#include "cuttlefish/host/libs/config/args_with_applied_config.h"

#include <stddef.h>

#include <array>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/contains.h"

namespace cuttlefish {

ArgsWithAppliedConfig::ArgsWithAppliedConfig(
    std::vector<std::string> args, std::vector<std::string> applied_configs,
    bool has_explicit_config_flag,
    std::vector<std::map<std::string, std::string, std::less<>>>
        per_instance_preset_flags)
    : args_(std::move(args)),
      applied_configs_(std::move(applied_configs)),
      has_explicit_config_flag_(has_explicit_config_flag),
      per_instance_preset_flags_(std::move(per_instance_preset_flags)) {}

bool ArgsWithAppliedConfig::IsPerInstancePresetFlag(absl::string_view flag) {
  static constexpr std::array kFlags = {
      "display", "display0", "display1", "display2", "display3", "touchpad",
  };
  return Contains(kFlags, flag);
}

std::vector<std::vector<std::string>>
ArgsWithAppliedConfig::PerInstancePresetArgs() const {
  std::vector<std::vector<std::string>> result;
  result.reserve(per_instance_preset_flags_.size());
  for (const auto& instance_flags : per_instance_preset_flags_) {
    std::vector<std::string> instance_args;
    for (const auto& [flag, value] : instance_flags) {
      if (IsPerInstancePresetFlag(flag)) {
        instance_args.push_back("--" + flag + "=" + value);
      }
    }
    result.push_back(std::move(instance_args));
  }
  return result;
}

bool ArgsWithAppliedConfig::HasExplicitPresetFlag(
    size_t instance_index, absl::string_view flag) const {
  if (!has_explicit_config_flag_ || per_instance_preset_flags_.empty()) {
    return false;
  }
  const size_t idx =
      instance_index < per_instance_preset_flags_.size() ? instance_index : 0;
  return per_instance_preset_flags_[idx].contains(flag);
}

}  // namespace cuttlefish
