//
// Copyright (C) 2026 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/media.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

MediaConfigsFragment::MediaConfigsFragment(
    std::vector<std::vector<CuttlefishConfig::MediaConfig>> configs)
    : configs_(std::move(configs)) {}

std::string MediaConfigsFragment::Name() const {
  return "MediaConfigsFragmentImpl";
}

Json::Value MediaConfigsFragment::Serialize() const {
  Json::Value instances_json(Json::arrayValue);
  for (const std::vector<CuttlefishConfig::MediaConfig>& instance_configs :
       configs_) {
    Json::Value configs_json(Json::arrayValue);
    for (const CuttlefishConfig::MediaConfig& config : instance_configs) {
      Json::Value json(Json::objectValue);
      json[kType] = static_cast<int>(config.type);
      json[kLensFacing] = config.lens_facing;
      configs_json.append(json);
    }
    instances_json.append(configs_json);
  }
  Json::Value root(Json::objectValue);
  root[kMediaConfigs] = instances_json;
  return root;
}

bool MediaConfigsFragment::Deserialize(const Json::Value& json) {
  const Json::Value& configs_json =
      json.isMember(kMediaConfigs) ? json[kMediaConfigs] : json;
  if (!configs_json.isArray()) {
    LOG(ERROR) << "Invalid value for " << kMediaConfigs;
    return false;
  }

  std::vector<std::vector<CuttlefishConfig::MediaConfig>> all_configs;
  for (const Json::Value& instance_json : configs_json) {
    if (!instance_json.isArray()) {
      LOG(ERROR) << "Invalid instance value for " << kMediaConfigs
                 << ", expected array of devices";
      return false;
    }
    std::vector<CuttlefishConfig::MediaConfig> instance_configs;
    for (const Json::Value& item : instance_json) {
      CuttlefishConfig::MediaConfig config = {};
      config.type =
          static_cast<CuttlefishConfig::MediaType>(item[kType].asInt());
      if (item.isMember(kLensFacing)) {
        config.lens_facing = item[kLensFacing].asString();
      }
      instance_configs.emplace_back(config);
    }
    all_configs.emplace_back(std::move(instance_configs));
  }

  configs_ = std::move(all_configs);
  return true;
}

}  // namespace cuttlefish
