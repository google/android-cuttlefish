/*
 * Copyright (C) 2020 The Android Open Source Project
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
#include <vector>

#include "fruit/fruit.h"

#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/feature/feature.h"

namespace cuttlefish {

class CustomActionConfigProvider : public FlagFeature, public ConfigFragment {
 public:
  virtual std::vector<CustomShellActionConfig> CustomShellActions(
      const std::string& id_str = std::string()) const = 0;
  virtual std::vector<CustomActionServerConfig> CustomActionServers(
      const std::string& id_str = std::string()) const = 0;
  virtual std::vector<CustomDeviceStateActionConfig> CustomDeviceStateActions(
      const std::string& id_str = std::string()) const = 0;
};

fruit::Component<fruit::Required<ConfigFlag>, CustomActionConfigProvider>
CustomActionsComponent();

}  // namespace cuttlefish
