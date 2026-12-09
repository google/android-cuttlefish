/*
 * Copyright (C) 2021 The Android Open Source Project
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

#include <fruit/fruit.h>
#include <stddef.h>

#include <string>
#include <vector>

#include "absl/strings/string_view.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/libs/feature/feature.h"

namespace cuttlefish {

class ConfigFlag : public FlagFeature {
 public:
  // True when presets were inferred from android-info.txt / default rather
  // than explicitly passed via --config.
  virtual bool IsDefault() const { return true; }

  // Per-instance `--flag=value` args loaded from cvd_config_<preset>.json for
  // flags handled per-instance by dedicated FlagFeatures.
  virtual const std::vector<std::vector<std::string>>& PerInstancePresetArgs()
      const {
    static const std::vector<std::vector<std::string>> kEmpty;
    return kEmpty;
  }

  // True if --config was explicitly passed and instance `instance_index`'s
  // preset file specified `flag`.
  virtual bool HasExplicitPresetFlag(size_t instance_index,
                                     absl::string_view flag) const {
    return false;
  }
};

fruit::Component<fruit::Required<SystemImageDirFlag>, ConfigFlag>
ConfigFlagComponent();

fruit::Component<ConfigFlag> ConfigFlagPlaceholder();

}  // namespace cuttlefish
