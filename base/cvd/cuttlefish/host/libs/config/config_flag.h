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

#include <string>
#include <vector>

#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/libs/feature/feature.h"

namespace cuttlefish {

class ConfigFlag : public FlagFeature {
 public:
  // Per-instance `--flag=value` args loaded from cvd_config_<preset>.json for
  // flags handled per-instance by dedicated FlagFeatures.
  virtual const std::vector<std::vector<std::string>>& PerInstancePresetArgs()
      const {
    static const std::vector<std::vector<std::string>> kEmpty;
    return kEmpty;
  }
};

fruit::Component<fruit::Required<SystemImageDirFlag>, ConfigFlag>
ConfigFlagComponent();

fruit::Component<ConfigFlag> ConfigFlagPlaceholder();

}  // namespace cuttlefish
