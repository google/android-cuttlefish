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

#include <optional>
#include <string>
#include <vector>

#include "fruit/fruit.h"

#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/feature.h"

namespace cuttlefish {

// Component to share data between DisplayConfigsFlag and
// DisplayConfigsFragment.
class DisplaysConfigs {
 public:
  virtual ~DisplaysConfigs() = default;

  virtual std::string Name() const = 0;

  virtual const std::vector<CuttlefishConfig::DisplayConfig>& GetConfigs()
      const = 0;
  virtual void SetConfigs(
      const std::vector<CuttlefishConfig::DisplayConfig>& configs) = 0;

  virtual const std::vector<CuttlefishConfig::DisplayConfig>& GetPresetConfigs(
      size_t instance_index) const = 0;
  virtual void SetPresetConfigs(
      std::vector<std::vector<CuttlefishConfig::DisplayConfig>> configs) = 0;
};

struct DisplayConfigInputs {
  std::optional<std::vector<CuttlefishConfig::DisplayConfig>> proto_displays;
  std::vector<CuttlefishConfig::DisplayConfig> cli_displays;
  std::vector<CuttlefishConfig::DisplayConfig> preset_displays;
  std::vector<CuttlefishConfig::DisplayConfig> guest_displays;
  bool explicit_config_preset = false;
  bool explicit_config_xy_res = false;
  bool explicit_xy_res = false;
  std::optional<CuttlefishConfig::DisplayConfig> fallback_xy_res;
};

// Resolves per-instance displays with precedence:
// explicit CLI --displays_{bin,text}proto > explicit CLI
// --display/--display0..3 > explicit CLI --x_res/--y_res > explicit CLI
// --config preset > guest_config > implicit preset (from android-info.txt) >
// fallback x_res/y_res.
std::vector<CuttlefishConfig::DisplayConfig> ResolveDisplayConfigs(
    const DisplayConfigInputs& inputs);

// Component to parse the --display command line flag and update the
// DisplayConfigs.
class DisplaysConfigsFlag : public FlagFeature {};

// Component to serialize and deserialize the DisplayConfigs to/from
// Json.
class DisplaysConfigsFragment : public ConfigFragment {};

fruit::Component<DisplaysConfigs> DisplaysConfigsComponent();

fruit::Component<fruit::Required<DisplaysConfigs, ConfigFlag>,
                 DisplaysConfigsFlag>
DisplaysConfigsFlagComponent();

fruit::Component<fruit::Required<DisplaysConfigs>, DisplaysConfigsFragment>
DisplaysConfigsFragmentComponent();

}  // namespace cuttlefish
