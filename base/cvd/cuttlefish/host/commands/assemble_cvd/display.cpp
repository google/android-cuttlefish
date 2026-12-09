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

#include <stddef.h>

#include <optional>
#include <ostream>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "fruit/macro.h"
#include "json/value.h"

#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/display.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class DisplaysConfigsImpl : public DisplaysConfigs {
 public:
  INJECT(DisplaysConfigsImpl()) {}

  const std::vector<CuttlefishConfig::DisplayConfig>& GetConfigs()
      const override {
    return display_configs_;
  }

  void SetConfigs(
      const std::vector<CuttlefishConfig::DisplayConfig>& configs) override {
    display_configs_ = configs;
  }

  const std::vector<CuttlefishConfig::DisplayConfig>& GetPresetConfigs(
      size_t instance_index) const override {
    static const std::vector<CuttlefishConfig::DisplayConfig> kEmpty;
    if (preset_display_configs_.empty()) {
      return kEmpty;
    }
    const size_t idx =
        instance_index < preset_display_configs_.size() ? instance_index : 0;
    return preset_display_configs_[idx];
  }

  void SetPresetConfigs(
      std::vector<std::vector<CuttlefishConfig::DisplayConfig>> configs)
      override {
    preset_display_configs_ = std::move(configs);
  }

  std::string Name() const override { return "DisplaysConfigsImpl"; }

 private:
  std::vector<CuttlefishConfig::DisplayConfig> display_configs_;
  std::vector<std::vector<CuttlefishConfig::DisplayConfig>>
      preset_display_configs_;
};

}  // namespace

fruit::Component<DisplaysConfigs> DisplaysConfigsComponent() {
  return fruit::createComponent()
      .bind<DisplaysConfigs, DisplaysConfigsImpl>()
      .addMultibinding<DisplaysConfigs, DisplaysConfigs>();
}

namespace {

class DisplaysConfigsFlagImpl : public DisplaysConfigsFlag {
 public:
  INJECT(DisplaysConfigsFlagImpl(DisplaysConfigs& configs,
                                 ConfigFlag& config_flag))
      : display_configs_(configs), config_flag_dependency_(config_flag) {}

  std::string Name() const override { return "DisplaysConfigsFlagImpl"; }

  std::unordered_set<FlagFeature*> Dependencies() const override {
    return {static_cast<FlagFeature*>(&config_flag_dependency_)};
  }

  Result<void> Process(std::vector<std::string>& args) override {
    display_configs_.SetConfigs(CF_EXPECT(ParseDisplayConfigsFromArgs(args)));
    std::vector<std::vector<CuttlefishConfig::DisplayConfig>> preset_configs;
    preset_configs.reserve(
        config_flag_dependency_.PerInstancePresetArgs().size());
    for (const std::vector<std::string>& instance_args :
         config_flag_dependency_.PerInstancePresetArgs()) {
      std::vector<std::string> args_copy = instance_args;
      preset_configs.push_back(
          CF_EXPECT(ParseDisplayConfigsFromArgs(args_copy)));
    }
    display_configs_.SetPresetConfigs(std::move(preset_configs));
    return {};
  }

  bool WriteGflagsCompatHelpXml(std::ostream& out) const override {
    Flag display_flag = Flag::StringFlag(kDisplayFlag).Help(kDisplayHelp);
    WriteGflagsCompatXml({display_flag}, out);
    return true;
  }

 private:
  DisplaysConfigs& display_configs_;
  ConfigFlag& config_flag_dependency_;
};

}  // namespace

fruit::Component<fruit::Required<DisplaysConfigs, ConfigFlag>,
                 DisplaysConfigsFlag>
DisplaysConfigsFlagComponent() {
  return fruit::createComponent()
      .bind<DisplaysConfigsFlag, DisplaysConfigsFlagImpl>()
      .addMultibinding<FlagFeature, DisplaysConfigsFlag>();
}

namespace {

class DisplaysConfigsFragmentImpl : public DisplaysConfigsFragment {
 public:
  INJECT(DisplaysConfigsFragmentImpl(DisplaysConfigs& displays_configs))
      : displays_configs_(displays_configs) {}

  std::string Name() const override { return "DisplaysConfigsFragmentImpl"; }

  Json::Value Serialize() const override {
    Json::Value display_configs_json(Json::arrayValue);
    for (const auto& display_configs : displays_configs_.GetConfigs()) {
      Json::Value display_config_json(Json::objectValue);
      display_config_json[kXRes] = display_configs.width;
      display_config_json[kYRes] = display_configs.height;
      display_config_json[kDpi] = display_configs.dpi;
      display_config_json[kRefreshRateHz] = display_configs.refresh_rate_hz;
      display_config_json[kOverlays] = display_configs.overlays;
      display_configs_json.append(display_config_json);
    }
    return display_configs_json;
  }

  bool Deserialize(const Json::Value& json) override {
    if (!json.isMember(kDisplayConfigs)) {
      LOG(ERROR) << "Invalid value for " << kDisplayConfigs;
      return false;
    }

    const Json::Value& displays_configs_json = json[kDisplayConfigs];

    std::vector<CuttlefishConfig::DisplayConfig> displays_configs;
    for (auto& display_config_json : displays_configs_json) {
      CuttlefishConfig::DisplayConfig display_config = {};
      display_config.width = display_config_json[kXRes].asInt();
      display_config.height = display_config_json[kYRes].asInt();
      display_config.dpi = display_config_json[kDpi].asInt();
      display_config.refresh_rate_hz =
          display_config_json[kRefreshRateHz].asInt();
      display_config.overlays = display_config_json[kOverlays].asString();
      displays_configs.emplace_back(display_config);
    }

    displays_configs_.SetConfigs(displays_configs);
    return true;
  }

 private:
  static constexpr char kDisplayConfigs[] = "display_configs";
  static constexpr char kXRes[] = "x_res";
  static constexpr char kYRes[] = "y_res";
  static constexpr char kDpi[] = "dpi";
  static constexpr char kRefreshRateHz[] = "refresh_rate_hz";
  static constexpr char kOverlays[] = "overlays";
  DisplaysConfigs& displays_configs_;
};

}  // namespace

fruit::Component<fruit::Required<DisplaysConfigs>, DisplaysConfigsFragment>
DisplaysConfigsFragmentComponent() {
  return fruit::createComponent()
      .bind<DisplaysConfigsFragment, DisplaysConfigsFragmentImpl>()
      .addMultibinding<ConfigFragment, DisplaysConfigsFragment>();
}

std::vector<CuttlefishConfig::DisplayConfig> ResolveDisplayConfigs(
    const DisplayConfigInputs& inputs) {
  auto warn_if_explicit_xy = [&]() {
    if (inputs.explicit_xy_res && inputs.fallback_xy_res.has_value()) {
      LOG(WARNING) << "Ignoring --x_res and --y_res when --display specified.";
    }
  };

  if (inputs.proto_displays.has_value() && !inputs.proto_displays->empty()) {
    warn_if_explicit_xy();
    return *inputs.proto_displays;
  }
  if (!inputs.cli_displays.empty()) {
    warn_if_explicit_xy();
    return inputs.cli_displays;
  }
  if (inputs.explicit_xy_res) {
    if (inputs.fallback_xy_res.has_value()) {
      return {*inputs.fallback_xy_res};
    }
    return {};
  }
  if (inputs.explicit_config_preset && !inputs.preset_displays.empty()) {
    return inputs.preset_displays;
  }
  if (inputs.explicit_config_xy_res) {
    if (inputs.fallback_xy_res.has_value()) {
      return {*inputs.fallback_xy_res};
    }
    return {};
  }
  if (!inputs.guest_displays.empty()) {
    return inputs.guest_displays;
  }
  if (!inputs.preset_displays.empty()) {
    return inputs.preset_displays;
  }
  if (inputs.fallback_xy_res.has_value()) {
    return {*inputs.fallback_xy_res};
  }
  return {};
}

}  // namespace cuttlefish
