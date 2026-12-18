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

#include <string>
#include <utility>
#include <vector>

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

  // Per-instance `--flag=value` args loaded from cvd_config_<preset>.json for
  // flags handled per-instance (display, display0..3, touchpad), kept separate
  // from `Args()` so they do not mix with explicit CLI flags or leak across
  // sibling instances.
  const std::vector<std::vector<std::string>>& PerInstancePresetArgs() const {
    return per_instance_preset_args_;
  }

 private:
  friend Result<ArgsWithAppliedConfig> ApplyConfigFlags(
      const SystemImageDirFlag& system_image_dir,
      std::vector<std::string> args);

  ArgsWithAppliedConfig(
      std::vector<std::string> args, std::vector<std::string> applied_configs,
      std::vector<std::vector<std::string>> per_instance_preset_args)
      : args_(std::move(args)),
        applied_configs_(std::move(applied_configs)),
        per_instance_preset_args_(std::move(per_instance_preset_args)) {}

  std::vector<std::string> args_;
  std::vector<std::string> applied_configs_;
  std::vector<std::vector<std::string>> per_instance_preset_args_;
};

}  // namespace cuttlefish
