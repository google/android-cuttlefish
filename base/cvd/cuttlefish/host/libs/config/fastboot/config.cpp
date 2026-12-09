/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include <string>

#include "absl/log/log.h"
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"

namespace cuttlefish {
namespace {

constexpr char kProxyFastboot[] = "proxy_fastboot";

}  // namespace

FastbootConfigFragment::FastbootConfigFragment(FastbootConfig& config)
    : config_(config) {}

std::string FastbootConfigFragment::Name() const {
  return "FastbootConfigFragmentImpl";
}

Json::Value FastbootConfigFragment::Serialize() const {
  Json::Value json;
  json[kProxyFastboot] = config_.ProxyFastboot();
  return json;
}

bool FastbootConfigFragment::Deserialize(const Json::Value& json) {
  if (!json.isMember(kProxyFastboot) ||
      json[kProxyFastboot].type() != Json::booleanValue) {
    LOG(ERROR) << "Invalid value for " << kProxyFastboot;
    return false;
  }
  config_.SetProxyFastboot(json[kProxyFastboot].asBool());
  return true;
}

fruit::Component<fruit::Required<FastbootConfig>, FastbootConfigFragment>
FastbootConfigFragmentComponent() {
  return fruit::createComponent()
      .registerConstructor<FastbootConfigFragment(FastbootConfig&)>()
      .addMultibinding<ConfigFragment, FastbootConfigFragment>();
}

}  // namespace cuttlefish
