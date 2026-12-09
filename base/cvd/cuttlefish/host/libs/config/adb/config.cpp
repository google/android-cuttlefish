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
#include <set>
#include <string>
#include <utility>

#include "absl/log/log.h"
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/adb/adb.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/config_fragment.h"

namespace cuttlefish {
namespace {

constexpr char kMode[] = "mode";
constexpr char kConnectorEnabled[] = "connector_enabled";

}  // namespace

AdbConfigFragment::AdbConfigFragment(AdbConfig& config) : config_(config) {}

std::string AdbConfigFragment::Name() const { return "AdbConfigFragmentImpl"; }

Json::Value AdbConfigFragment::Serialize() const {
  Json::Value json;
  json[kMode] = Json::Value(Json::arrayValue);
  for (const AdbMode mode : config_.Modes()) {
    json[kMode].append(AdbModeToString(mode));
  }
  json[kConnectorEnabled] = config_.RunConnector();
  return json;
}

bool AdbConfigFragment::Deserialize(const Json::Value& json) {
  if (!json.isMember(kMode) || json[kMode].type() != Json::arrayValue) {
    LOG(ERROR) << "Invalid value for " << kMode;
    return false;
  }
  std::set<AdbMode> modes;
  for (const Json::Value& mode : json[kMode]) {
    if (mode.type() != Json::stringValue) {
      LOG(ERROR) << "Invalid mode type" << mode;
      return false;
    }
    modes.insert(StringToAdbMode(mode.asString()));
  }
  config_.SetModes(std::move(modes));

  if (!json.isMember(kConnectorEnabled) ||
      json[kConnectorEnabled].type() != Json::booleanValue) {
    LOG(ERROR) << "Invalid value for " << kConnectorEnabled;
    return false;
  }
  config_.SetRunConnector(json[kConnectorEnabled].asBool());
  return true;
}

fruit::Component<fruit::Required<AdbConfig>, AdbConfigFragment>
AdbConfigFragmentComponent() {
  return fruit::createComponent()
      .registerConstructor<AdbConfigFragment(AdbConfig&)>()
      .addMultibinding<ConfigFragment, AdbConfigFragment>();
}

}  // namespace cuttlefish
