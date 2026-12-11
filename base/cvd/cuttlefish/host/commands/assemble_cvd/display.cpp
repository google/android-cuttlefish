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

#include "cuttlefish/host/commands/assemble_cvd/display.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

DisplaysConfigsFragment::DisplaysConfigsFragment(
    std::vector<CuttlefishConfig::DisplayConfig> configs)
    : configs_(std::move(configs)) {}

std::string DisplaysConfigsFragment::Name() const {
  return "DisplaysConfigsFragmentImpl";
}

Json::Value DisplaysConfigsFragment::Serialize() const {
  Json::Value display_configs_json(Json::arrayValue);
  for (const CuttlefishConfig::DisplayConfig& display_config : configs_) {
    Json::Value display_config_json(Json::objectValue);
    display_config_json[kXRes] = display_config.width;
    display_config_json[kYRes] = display_config.height;
    display_config_json[kDpi] = display_config.dpi;
    display_config_json[kRefreshRateHz] = display_config.refresh_rate_hz;
    display_config_json[kOverlays] = display_config.overlays;
    display_configs_json.append(display_config_json);
  }
  return display_configs_json;
}

bool DisplaysConfigsFragment::Deserialize(const Json::Value& json) {
  if (!json.isMember(kDisplayConfigs)) {
    LOG(ERROR) << "Invalid value for " << kDisplayConfigs;
    return false;
  }

  const Json::Value& displays_configs_json = json[kDisplayConfigs];

  std::vector<CuttlefishConfig::DisplayConfig> displays_configs;
  for (const Json::Value& display_config_json : displays_configs_json) {
    CuttlefishConfig::DisplayConfig display_config = {};
    display_config.width = display_config_json[kXRes].asInt();
    display_config.height = display_config_json[kYRes].asInt();
    display_config.dpi = display_config_json[kDpi].asInt();
    display_config.refresh_rate_hz =
        display_config_json[kRefreshRateHz].asInt();
    display_config.overlays = display_config_json[kOverlays].asString();
    displays_configs.emplace_back(display_config);
  }

  configs_ = std::move(displays_configs);
  return true;
}

}  // namespace cuttlefish
