/*
 * Copyright (C) 2018 The Android Open Source Project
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

#include "fruit/fruit.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/feature/kernel_log_pipe_provider.h"

namespace cuttlefish {

class AdbConfigFragment : public ConfigFragment {
 public:
  explicit AdbConfigFragment(AdbConfig& config);

  std::string Name() const override;
  Json::Value Serialize() const override;
  bool Deserialize(const Json::Value& json) override;

 private:
  AdbConfig& config_;
};

class AdbConfigFlag : public FlagFeature {};

fruit::Component<AdbConfig> AdbConfigComponent();
fruit::Component<fruit::Required<AdbConfig, ConfigFlag>, AdbConfigFlag>
AdbConfigFlagComponent();
fruit::Component<fruit::Required<AdbConfig>, AdbConfigFragment>
AdbConfigFragmentComponent();
fruit::Component<fruit::Required<KernelLogPipeProvider, const AdbConfig,
                                 const CuttlefishConfig,
                                 const CuttlefishConfig::InstanceSpecific>>
LaunchAdbComponent();

}  // namespace cuttlefish
