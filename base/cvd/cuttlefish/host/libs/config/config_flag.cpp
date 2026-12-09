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

#include "cuttlefish/host/libs/config/config_flag.h"

#include <stddef.h>

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "fmt/ranges.h"
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "fruit/macro.h"
#include "gflags/gflags.h"
#include "json/value.h"
#include "json/writer.h"

#include "cuttlefish/common/libs/key_equals_value/key_equals_value.h"
#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/result/result.h"

using gflags::FlagSettingMode::SET_FLAGS_DEFAULT;

namespace cuttlefish {

namespace {

constexpr auto kDefaultConfig = "phone";

std::string VectorizedFlagValue(const std::vector<std::string>& value) {
  return absl::StrJoin(value, ",");
}

class ConfigReader : public FlagFeature {
 public:
  INJECT(ConfigReader()) = default;

  bool HasConfig(const std::string& name) const {
    return allowed_config_presets_.count(name) > 0;
  }
  const std::set<std::string>& AvailableConfigs() const {
    return allowed_config_presets_;
  }
  Result<Json::Value> ReadConfig(const std::string& name) const {
    auto path =
        DefaultHostArtifactsPath("etc/cvd_config/cvd_config_" + name + ".json");
    std::string config_contents = CF_EXPECTF(
        ReadFileContents(path), "Could not read config file \"{}\"", path);
    return CF_EXPECTF(ParseJson(config_contents),
                      "Could not parse config file \"{}\"", path);
  }

  // FlagFeature
  std::string Name() const override { return "ConfigReader"; }
  std::unordered_set<FlagFeature*> Dependencies() const override { return {}; }
  Result<void> Process(std::vector<std::string>&) override {
    auto config_path = DefaultHostArtifactsPath("etc/cvd_config");
    if (!DirectoryExists(config_path)) {
      return {};
    }
    std::vector<std::string> dir_contents =
        CF_EXPECT(DirectoryContents(config_path));
    for (const std::string& file : dir_contents) {
      absl::string_view local_file(file);
      if (absl::ConsumePrefix(&local_file, "cvd_config_") &&
          absl::ConsumeSuffix(&local_file, ".json")) {
        allowed_config_presets_.emplace(local_file);
      }
    }
    return {};
  }
  bool WriteGflagsCompatHelpXml(std::ostream&) const override { return true; }

 private:
  std::set<std::string> allowed_config_presets_;
};

// TODO(b/543955575): apply to all flags. Previous attempts hit issues
// b/554046764
bool ShouldPadWithUnset(absl::string_view flag) {
  static constexpr std::array kFlags = {
      "dpi",
      "enable_vhal_proxy_server",
      "gpu_mode",
      "memory_mb",
      "refresh_rate_hz",
      "use_sdcard",
      "x_res",
      "y_res",
  };
  return Contains(kFlags, flag);
}

// Non-gflag flags consumed per-instance by dedicated FlagFeatures via
// ConfigFlag::PerInstancePresetArgs(), so they stay separate from explicit CLI
// flags and do not leak across instances.
bool IsHandledPerInstanceByFeature(absl::string_view flag) {
  static constexpr std::array kFlags = {
      "display", "display0", "display1", "display2", "display3", "touchpad",
  };
  return Contains(kFlags, flag);
}

class ConfigFlagImpl : public ConfigFlag {
 public:
  INJECT(ConfigFlagImpl(ConfigReader& cr, SystemImageDirFlag& s))
      : config_reader_(cr),
        system_image_dir_flag_(s),
        configs_(s.Size(), kDefaultConfig),
        is_default_(true),
        flag_(
            Flag::StringFlag("config")
                .Help("Config preset name. Will automatically set flag fields "
                      "using the values from this file of presets. See "
                      "device/google/cuttlefish/shared/config/config_*.json "
                      "for possible values.")
                .Getter([this]() { return VectorizedFlagValue(configs_); })
                .Setter([this](absl::string_view arg) -> Result<void> {
                  CF_EXPECT(ChooseConfigs(arg));
                  return {};
                })) {}

  bool IsDefault() const override { return is_default_; }
  const std::vector<std::vector<std::string>>& PerInstancePresetArgs()
      const override {
    return per_instance_preset_args_;
  }
  bool HasExplicitPresetFlag(size_t instance_index,
                             absl::string_view flag) const override {
    if (is_default_ || per_instance_preset_flag_names_.empty()) {
      return false;
    }
    const size_t idx = instance_index < per_instance_preset_flag_names_.size()
                           ? instance_index
                           : 0;
    return per_instance_preset_flag_names_[idx].contains(flag);
  }

  std::string Name() const override { return "ConfigFlagImpl"; }
  std::unordered_set<FlagFeature*> Dependencies() const override {
    return {
        static_cast<FlagFeature*>(&config_reader_),
    };
  }
  Result<void> Process(std::vector<std::string>& args) override {
    CF_EXPECT(ConsumeFlags({flag_}, args), "Failed to parse `--config` flag");

    if (is_default_) {
      configs_.resize(system_image_dir_flag_.Size());
      // The default value is read from android_info.txt when available
      for (size_t i = 0; i < configs_.size(); ++i) {
        std::optional<std::string> info_cfg = FindAndroidInfoConfig(i);
        configs_[i] = info_cfg.value_or(kDefaultConfig);
      }
    }
    std::map<std::string, std::vector<std::string>> flags;
    per_instance_preset_args_.assign(configs_.size(), {});
    per_instance_preset_flag_names_.assign(configs_.size(), {});
    VLOG(0) << "Launching CVD using --config='" << VectorizedFlagValue(configs_)
            << "'";
    for (size_t i = 0; i < configs_.size(); ++i) {
      Result<Json::Value> config_values_res =
          config_reader_.ReadConfig(configs_[i]);
      if (!config_values_res.has_value()) {
        LOG(WARNING) << "Config '" << configs_[i]
                     << "' not found: " << config_values_res.error();
        continue;
      }
      Json::Value config_values = CF_EXPECT(std::move(config_values_res));
      for (const std::string& flag : config_values.getMemberNames()) {
        std::string value;
        if (flag == "custom_actions") {
          Json::StreamWriterBuilder factory;
          value = Json::writeString(factory, config_values[flag]);
        } else {
          value = config_values[flag].asString();
        }
        per_instance_preset_flag_names_[i].insert(flag);
        if (IsHandledPerInstanceByFeature(flag)) {
          per_instance_preset_args_[i].push_back("--" + flag + "=" + value);
          continue;
        }
        if (ShouldPadWithUnset(flag)) {
          CF_EXPECTF(
              value.find(',') == std::string::npos,
              "Flag '--{}' contains commas in its preset value; vectorizing "
              "with 'unset' across instances creates invalid syntax.",
              flag);
          auto [flag_values_it, _] =
              flags.try_emplace(flag, configs_.size(), "unset");
          auto& flag_values = flag_values_it->second;
          flag_values[i] = value;
        } else {
          flags[flag].push_back(value);
        }
      }
    }
    for (const auto& [flag, values] : flags) {
      auto value = VectorizedFlagValue(values);
      args.insert(args.begin(), "--" + flag + "=" + value);
      std::string default_value = value;
      gflags::CommandLineFlagInfo flag_info;
      if (gflags::GetCommandLineFlagInfo(flag.c_str(), &flag_info)) {
        std::vector<std::string> default_values = values;
        for (auto& v : default_values) {
          if (v == "unset" || v == "\"unset\"") {
            v = flag_info.default_value;
          }
        }
        default_value = VectorizedFlagValue(default_values);
      }
      // To avoid the flag forwarder from thinking this song is different from a
      // default. Should fail silently if the flag doesn't exist.
      gflags::SetCommandLineOptionWithMode(flag.c_str(), default_value.c_str(),
                                           SET_FLAGS_DEFAULT);
    }
    return {};
  }
  bool WriteGflagsCompatHelpXml(std::ostream& out) const override {
    WriteGflagsCompatXml(flag_, out);
    return true;
  }

 private:
  Result<void> ChooseConfigs(absl::string_view value) {
    std::vector<std::string> configs = absl::StrSplit(value, ",");
    for (const auto& name : configs) {
      CF_EXPECTF(config_reader_.HasConfig(name),
                 "Invalid --config option '{}'. Valid options: [{}]", name,
                 fmt::join(config_reader_.AvailableConfigs(), ","));
    }
    configs_ = configs;
    is_default_ = false;
    return {};
  }
  std::optional<std::string> FindAndroidInfoConfig(size_t index) const {
    const std::string info_path =
        system_image_dir_flag_.ForIndex(index) + "/android-info.txt";
    if (!FileExists(info_path)) {
      return {};
    }
    VLOG(0) << "Reading --config option from: " << info_path;
    Result<std::string> android_info_result = ReadFileContents(info_path);
    if (!android_info_result.has_value()) {
      return {};
    }
    std::string android_info = std::move(*android_info_result);
    Result<std::map<std::string, std::string, std::less<void>>> parsed_config =
        ParseKeyEqualsValue(android_info);
    if (!parsed_config.has_value()) {
      return {};
    }
    auto config_it = parsed_config->find("config");
    if (config_it == parsed_config->end()) {
      return {};
    }
    if (!config_reader_.HasConfig(config_it->second)) {
      LOG(WARNING) << info_path << " contains invalid config preset: '"
                   << config_it->second << "'.";
      return {};
    }
    return config_it->second;
  }

  ConfigReader& config_reader_;
  SystemImageDirFlag& system_image_dir_flag_;
  std::vector<std::string> configs_;
  std::vector<std::vector<std::string>> per_instance_preset_args_;
  std::vector<std::set<std::string, std::less<>>>
      per_instance_preset_flag_names_;
  bool is_default_;
  Flag flag_;
};

class ConfigFlagPlaceholderImpl : public ConfigFlag {
 public:
  INJECT(ConfigFlagPlaceholderImpl()) {}

  std::string Name() const override { return "ConfigFlagPlaceholderImpl"; }
  std::unordered_set<FlagFeature*> Dependencies() const override { return {}; }
  Result<void> Process(std::vector<std::string>&) override { return {}; }
  bool WriteGflagsCompatHelpXml(std::ostream&) const override { return true; }
};

}  // namespace

fruit::Component<fruit::Required<SystemImageDirFlag>, ConfigFlag>
ConfigFlagComponent() {
  return fruit::createComponent()
      .addMultibinding<FlagFeature, ConfigReader>()
      .bind<ConfigFlag, ConfigFlagImpl>()
      .addMultibinding<FlagFeature, ConfigFlag>()
      .addMultibinding<ConfigFlag, ConfigFlag>();
}

fruit::Component<ConfigFlag> ConfigFlagPlaceholder() {
  return fruit::createComponent()
      .addMultibinding<FlagFeature, ConfigFlag>()
      .addMultibinding<ConfigFlag, ConfigFlag>()
      .bind<ConfigFlag, ConfigFlagPlaceholderImpl>();
}

}  // namespace cuttlefish
