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

#include "cuttlefish/host/libs/config/apply_config_flags.h"

#include <stddef.h>

#include <array>
#include <functional>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "fmt/ranges.h"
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
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kDefaultConfig[] = "phone";

std::string VectorizedFlagValue(const std::vector<std::string>& value) {
  return absl::StrJoin(value, ",");
}

Flag ConfigPresetFlag(const std::vector<std::string>& configs) {
  return Flag::StringFlag("config")
      .Help(
          "Config preset name. Will automatically set flag fields "
          "using the values from this file of presets. See "
          "device/google/cuttlefish/shared/config/config_*.json "
          "for possible values.")
      .Getter([&configs]() { return VectorizedFlagValue(configs); });
}

Result<std::set<std::string>> DiscoverAvailableConfigs() {
  std::set<std::string> allowed_config_presets;
  const std::string config_path = DefaultHostArtifactsPath("etc/cvd_config");
  if (!DirectoryExists(config_path)) {
    return allowed_config_presets;
  }
  const std::vector<std::string> dir_contents =
      CF_EXPECT(DirectoryContents(config_path));
  for (const std::string& file : dir_contents) {
    absl::string_view local_file(file);
    if (absl::ConsumePrefix(&local_file, "cvd_config_") &&
        absl::ConsumeSuffix(&local_file, ".json")) {
      allowed_config_presets.emplace(local_file);
    }
  }
  return allowed_config_presets;
}

Result<Json::Value> ReadConfigPreset(const std::string& name) {
  const std::string path =
      DefaultHostArtifactsPath("etc/cvd_config/cvd_config_" + name + ".json");
  const std::string config_contents = CF_EXPECTF(
      ReadFileContents(path), "Could not read config file \"{}\"", path);
  return CF_EXPECTF(ParseJson(config_contents),
                    "Could not parse config file \"{}\"", path);
}

// TODO(b/543955575): apply to all flags. Previous attempts hit issues
// b/554046764
bool ShouldPadWithUnset(absl::string_view flag) {
  static constexpr std::array kFlags = {
      "blank_data_image_mb",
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

// Non-gflag flags consumed per-instance via
// ArgsWithAppliedConfig::PerInstancePresetArgs(), so they stay separate from
// explicit CLI flags and do not leak across instances.
bool IsPerInstancePresetFlag(absl::string_view flag) {
  static constexpr std::array kFlags = {
      "display", "display0", "display1", "display2", "display3", "touchpad",
  };
  return Contains(kFlags, flag);
}

Result<std::string> FindAndroidInfoConfig(
    const SystemImageDirFlag& system_image_dir, size_t index,
    const std::set<std::string>& allowed_config_presets) {
  const std::string info_path =
      system_image_dir.ForIndex(index) + "/android-info.txt";
  CF_EXPECTF(FileExists(info_path), "\"{}\" does not exist", info_path);
  VLOG(0) << "Reading --config option from: " << info_path;
  const std::string android_info = CF_EXPECT(ReadFileContents(info_path));
  const std::map<std::string, std::string, std::less<void>> parsed_config =
      CF_EXPECT(ParseKeyEqualsValue(android_info));
  const auto config_it = parsed_config.find("config");
  CF_EXPECTF(config_it != parsed_config.end(),
             "\"config\" key not found in \"{}\"", info_path);
  if (allowed_config_presets.count(config_it->second) == 0) {
    LOG(WARNING) << info_path << " contains invalid config preset: '"
                 << config_it->second << "'.";
    return CF_ERRF("{} contains invalid config preset: '{}'", info_path,
                   config_it->second);
  }
  return config_it->second;
}

}  // namespace

Result<ArgsWithAppliedConfig> ApplyConfigFlags(
    const SystemImageDirFlag& system_image_dir, std::vector<std::string> args) {
  const std::set<std::string> allowed_config_presets =
      CF_EXPECT(DiscoverAvailableConfigs());

  std::vector<std::string> configs(system_image_dir.Size(), kDefaultConfig);
  bool is_default = true;
  const Flag config_flag = ConfigPresetFlag(configs).Setter(
      [&allowed_config_presets, &configs,
       &is_default](absl::string_view value) -> Result<void> {
        std::vector<std::string> chosen = absl::StrSplit(value, ',');
        for (const std::string& name : chosen) {
          CF_EXPECTF(allowed_config_presets.count(name) > 0,
                     "Invalid --config option '{}'. Valid options: [{}]", name,
                     fmt::join(allowed_config_presets, ","));
        }
        configs = std::move(chosen);
        is_default = false;
        return {};
      });

  CF_EXPECT(ConsumeFlags({config_flag}, args),
            "Failed to parse `--config` flag");

  if (is_default) {
    // The default value is read from android-info.txt when available.
    for (size_t i = 0; i < configs.size(); ++i) {
      const Result<std::string> info_cfg =
          FindAndroidInfoConfig(system_image_dir, i, allowed_config_presets);
      configs[i] = info_cfg.value_or(kDefaultConfig);
    }
  }

  std::map<std::string, std::vector<std::string>> flags;
  std::vector<std::vector<std::string>> per_instance_preset_args(
      configs.size());
  VLOG(0) << "Launching CVD using --config='" << VectorizedFlagValue(configs)
          << "'";
  for (size_t i = 0; i < configs.size(); ++i) {
    Result<Json::Value> config_values_res = ReadConfigPreset(configs[i]);
    if (!config_values_res.has_value()) {
      LOG(WARNING) << "Config '" << configs[i]
                   << "' not found: " << config_values_res.error();
      continue;
    }
    const Json::Value config_values = CF_EXPECT(std::move(config_values_res));
    for (const std::string& flag : config_values.getMemberNames()) {
      std::string value;
      if (flag == "custom_actions") {
        const Json::StreamWriterBuilder factory;
        value = Json::writeString(factory, config_values[flag]);
      } else {
        value = config_values[flag].asString();
      }
      if (IsPerInstancePresetFlag(flag)) {
        per_instance_preset_args[i].push_back("--" + flag + "=" + value);
        continue;
      }
      if (ShouldPadWithUnset(flag)) {
        CF_EXPECTF(
            value.find(',') == std::string::npos,
            "Flag '--{}' contains commas in its preset value; vectorizing "
            "with 'unset' across instances creates invalid syntax.",
            flag);
        auto [flag_values_it, inserted] =
            flags.try_emplace(flag, configs.size(), "unset");
        std::vector<std::string>& flag_values = flag_values_it->second;
        flag_values[i] = value;
      } else {
        flags[flag].push_back(value);
      }
    }
  }

  std::vector<std::string> applied_args;
  applied_args.reserve(flags.size() + args.size());
  for (const auto& [flag, values] : flags) {
    const std::string value = VectorizedFlagValue(values);
    applied_args.push_back("--" + flag + "=" + value);
    std::string default_value = value;
    gflags::CommandLineFlagInfo flag_info;
    if (gflags::GetCommandLineFlagInfo(flag.c_str(), &flag_info)) {
      const std::vector<absl::string_view> existing_defaults =
          absl::StrSplit(flag_info.default_value, ',');
      std::vector<std::string> default_values = values;
      for (size_t i = 0; i < default_values.size(); ++i) {
        if (default_values[i] == "unset" || default_values[i] == "\"unset\"") {
          const size_t idx = i < existing_defaults.size() ? i : 0;
          default_values[i] = std::string(existing_defaults[idx]);
        }
      }
      default_value = VectorizedFlagValue(default_values);
    }
    // To avoid the flag forwarder from thinking this flag is different from a
    // default. Should fail silently if the flag doesn't exist.
    gflags::SetCommandLineOptionWithMode(
        flag.c_str(), default_value.c_str(),
        gflags::FlagSettingMode::SET_FLAGS_DEFAULT);
  }
  for (std::string& arg : args) {
    applied_args.push_back(std::move(arg));
  }

  return ArgsWithAppliedConfig(std::move(applied_args), std::move(configs),
                               std::move(per_instance_preset_args));
}

void WriteConfigFlagHelpXml(const ArgsWithAppliedConfig& args,
                            std::ostream& out) {
  WriteGflagsCompatXml(ConfigPresetFlag(args.AppliedConfigs()), out);
}

}  // namespace cuttlefish
