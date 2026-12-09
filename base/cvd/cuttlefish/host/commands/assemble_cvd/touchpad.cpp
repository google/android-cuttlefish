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

#include "cuttlefish/host/commands/assemble_cvd/touchpad.h"

#include <stddef.h>

#include <ostream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "fruit/macro.h"

#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/touchpad.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class TouchpadsConfigsImpl : public TouchpadsConfigs {
 public:
  INJECT(TouchpadsConfigsImpl()) {}

  const std::vector<CuttlefishConfig::TouchpadConfig>& GetConfigs()
      const override {
    return touchpad_configs_;
  }

  void SetConfigs(
      const std::vector<CuttlefishConfig::TouchpadConfig>& configs) override {
    touchpad_configs_ = configs;
  }

  const std::vector<CuttlefishConfig::TouchpadConfig>& GetPresetConfigs(
      size_t instance_index) const override {
    static const std::vector<CuttlefishConfig::TouchpadConfig> kEmpty;
    if (preset_touchpad_configs_.empty()) {
      return kEmpty;
    }
    const size_t idx =
        instance_index < preset_touchpad_configs_.size() ? instance_index : 0;
    return preset_touchpad_configs_[idx];
  }

  void SetPresetConfigs(
      std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> configs)
      override {
    preset_touchpad_configs_ = std::move(configs);
  }

  std::string Name() const override { return "TouchpadsConfigsImpl"; }

 private:
  std::vector<CuttlefishConfig::TouchpadConfig> touchpad_configs_;
  std::vector<std::vector<CuttlefishConfig::TouchpadConfig>>
      preset_touchpad_configs_;
};

}  // namespace

fruit::Component<TouchpadsConfigs> TouchpadsConfigsComponent() {
  return fruit::createComponent()
      .bind<TouchpadsConfigs, TouchpadsConfigsImpl>()
      .addMultibinding<TouchpadsConfigs, TouchpadsConfigs>();
}

namespace {

class TouchpadsConfigsFlagImpl : public TouchpadsConfigsFlag {
 public:
  INJECT(TouchpadsConfigsFlagImpl(TouchpadsConfigs& configs,
                                  ConfigFlag& config_flag))
      : touchpad_configs_(configs), config_flag_dependency_(config_flag) {}

  std::string Name() const override { return "TouchpadsConfigsFlagImpl"; }

  std::unordered_set<FlagFeature*> Dependencies() const override {
    return {static_cast<FlagFeature*>(&config_flag_dependency_)};
  }

  Result<void> Process(std::vector<std::string>& args) override {
    touchpad_configs_.SetConfigs(CF_EXPECT(ParseTouchpadConfigsFromArgs(args)));
    std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> preset_configs;
    preset_configs.reserve(
        config_flag_dependency_.PerInstancePresetArgs().size());
    for (const std::vector<std::string>& instance_args :
         config_flag_dependency_.PerInstancePresetArgs()) {
      std::vector<std::string> args_copy = instance_args;
      preset_configs.push_back(
          CF_EXPECT(ParseTouchpadConfigsFromArgs(args_copy)));
    }
    touchpad_configs_.SetPresetConfigs(std::move(preset_configs));
    return {};
  }

  bool WriteGflagsCompatHelpXml(std::ostream& out) const override {
    Flag touchpad_flag = Flag::StringFlag(kTouchpadFlag).Help(kTouchpadHelp);
    WriteGflagsCompatXml({touchpad_flag}, out);
    return true;
  }

 private:
  TouchpadsConfigs& touchpad_configs_;
  ConfigFlag& config_flag_dependency_;
};

}  // namespace

fruit::Component<fruit::Required<TouchpadsConfigs, ConfigFlag>,
                 TouchpadsConfigsFlag>
TouchpadsConfigsFlagComponent() {
  return fruit::createComponent()
      .bind<TouchpadsConfigsFlag, TouchpadsConfigsFlagImpl>()
      .addMultibinding<FlagFeature, TouchpadsConfigsFlag>();
}

std::vector<CuttlefishConfig::TouchpadConfig> ResolveTouchpadConfigs(
    const std::vector<CuttlefishConfig::TouchpadConfig>& cli_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& preset_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& guest_touchpads,
    bool explicit_config_preset) {
  if (!cli_touchpads.empty()) {
    return cli_touchpads;
  }
  if (explicit_config_preset && !preset_touchpads.empty()) {
    return preset_touchpads;
  }
  if (!guest_touchpads.empty()) {
    return guest_touchpads;
  }
  return preset_touchpads;
}

}  // namespace cuttlefish
