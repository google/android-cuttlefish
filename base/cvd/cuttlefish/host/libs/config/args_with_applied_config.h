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

#include <stddef.h>

#include <array>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

class SystemImageDirFlag;

// Command-line arguments after the --config preset (or the guest's
// android-info.txt / default config) has been consumed and its preset flags
// have been prepended as defaults.
//
// Only ApplyConfigFlags() can construct this type. Flag parsers that depend on
// preset flags already being applied accept ArgsWithAppliedConfig& so that the
// required ordering is enforced at compile time.
class ArgsWithAppliedConfig {
 public:
  // The remaining CLI arguments with the expanded preset flags
  // ("--<flag>=<value>" from etc/cvd_config/cvd_config_<name>.json) prepended
  // as defaults and "--config" already consumed. Downstream flag parsers read
  // and consume their flags from this vector.
  std::vector<std::string>& Args() { return args_; }
  const std::vector<std::string>& Args() const { return args_; }

  // The resolved config preset name per instance (e.g., {"phone"} or
  // {"auto", "phone"}), determined from --config, android-info.txt, or the
  // default preset. Used by WriteConfigFlagHelpXml() to report --config's
  // effective value in --helpxml.
  const std::vector<std::string>& AppliedConfigs() const {
    return applied_configs_;
  }

  // True when --config was explicitly passed rather than inferred from
  // android-info.txt / default.
  bool HasExplicitConfigFlag() const { return has_explicit_config_flag_; }

  // Non-gflag flags handled per-instance (display, display0..3, touchpad),
  // kept separate from `Args()` so they do not mix with explicit CLI flags or
  // leak across sibling instances.
  static bool IsPerInstancePresetFlag(absl::string_view flag) {
    static constexpr std::array kFlags = {
        "display", "display0", "display1", "display2", "display3", "touchpad",
    };
    return Contains(kFlags, flag);
  }

  // Per-instance `--flag=value` args loaded from cvd_config_<preset>.json for
  // flags handled per-instance (display, display0..3, touchpad).
  std::vector<std::vector<std::string>> PerInstancePresetArgs() const {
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

  // True if --config was explicitly passed and instance `instance_index`'s
  // preset file specified `flag`.
  bool HasExplicitPresetFlag(size_t instance_index,
                             absl::string_view flag) const {
    if (!has_explicit_config_flag_ || per_instance_preset_flags_.empty()) {
      return false;
    }
    const size_t idx =
        instance_index < per_instance_preset_flags_.size() ? instance_index : 0;
    return per_instance_preset_flags_[idx].contains(flag);
  }

 private:
  friend Result<ArgsWithAppliedConfig> ApplyConfigFlags(
      const SystemImageDirFlag& system_image_dir,
      std::vector<std::string> args);

  ArgsWithAppliedConfig(
      std::vector<std::string> args, std::vector<std::string> applied_configs,
      bool has_explicit_config_flag,
      std::vector<std::map<std::string, std::string, std::less<>>>
          per_instance_preset_flags)
      : args_(std::move(args)),
        applied_configs_(std::move(applied_configs)),
        has_explicit_config_flag_(has_explicit_config_flag),
        per_instance_preset_flags_(std::move(per_instance_preset_flags)) {}

  std::vector<std::string> args_;
  std::vector<std::string> applied_configs_;
  bool has_explicit_config_flag_ = false;
  std::vector<std::map<std::string, std::string, std::less<>>>
      per_instance_preset_flags_;
};

}  // namespace cuttlefish
