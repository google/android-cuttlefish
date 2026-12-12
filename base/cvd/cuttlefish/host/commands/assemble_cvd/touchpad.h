//
// Copyright (C) 2023 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include <stddef.h>

#include <string>
#include <vector>

#include "fruit/component.h"

#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/feature.h"

namespace cuttlefish {

// Component to share data between TouchpadConfigsFlag and
// TouchpadConfigsFragment.
class TouchpadsConfigs {
 public:
  virtual ~TouchpadsConfigs() = default;

  virtual std::string Name() const = 0;

  virtual const std::vector<CuttlefishConfig::TouchpadConfig>& GetConfigs()
      const = 0;
  virtual void SetConfigs(
      const std::vector<CuttlefishConfig::TouchpadConfig>& configs) = 0;

  virtual const std::vector<CuttlefishConfig::TouchpadConfig>& GetPresetConfigs(
      size_t instance_index) const = 0;
  virtual void SetPresetConfigs(
      std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> configs) = 0;
};

// Resolves per-instance touchpads with precedence:
// explicit CLI --touchpad > explicit CLI --config preset > guest_config >
// implicit preset (from android-info.txt).
std::vector<CuttlefishConfig::TouchpadConfig> ResolveTouchpadConfigs(
    const std::vector<CuttlefishConfig::TouchpadConfig>& cli_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& preset_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& guest_touchpads,
    bool explicit_config_preset);

// Component to parse the --touchpad command line flag and update the
// TouchpadConfigs.
class TouchpadsConfigsFlag : public FlagFeature {};

fruit::Component<TouchpadsConfigs> TouchpadsConfigsComponent();

fruit::Component<fruit::Required<TouchpadsConfigs, ConfigFlag>,
                 TouchpadsConfigsFlag>
TouchpadsConfigsFlagComponent();

}  // namespace cuttlefish
