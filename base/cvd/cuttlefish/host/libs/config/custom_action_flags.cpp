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
#include "cuttlefish/host/libs/config/custom_action_flags.h"

#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/string_view.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

std::string DefaultCustomActionConfig() {
  const std::string custom_action_config_dir =
      DefaultHostArtifactsPath("etc/cvd_custom_action_config");
  if (DirectoryExists(custom_action_config_dir)) {
    Result<std::vector<std::string>> directory_contents_result =
        DirectoryContents(custom_action_config_dir);
    CHECK(directory_contents_result.has_value())
        << directory_contents_result.error();
    const std::vector<std::string> custom_action_configs =
        std::move(*directory_contents_result);
    if (custom_action_configs.size() > 1) {
      LOG(ERROR) << "Expected at most one custom action config in "
                 << custom_action_config_dir << ". Please delete extras.";
    } else if (custom_action_configs.size() == 1) {
      for (const std::string& config : custom_action_configs) {
        if (absl::EndsWithIgnoreCase(config, ".json")) {
          const std::string full_path = custom_action_config_dir + "/" + config;
          if (FileExists(full_path)) {
            return full_path;
          }
          LOG(WARNING)
              << "Default custom action config " << full_path
              << " exists in directory but is not accessible (broken symlink?)";
        }
      }
    }
  }
  return "";
}

Flag CustomActionConfigFlag() {
  return Flag::StringFlag("custom_action_config")
      .Help(
          "Path to a custom action config JSON. Defaults to the file "
          "provided by build variable CVD_CUSTOM_ACTION_CONFIG. If "
          "this build variable is empty then the custom action "
          "config will be empty as well.")
      .Getter([]() { return DefaultCustomActionConfig(); });
}

Flag CustomActionsFlag() {
  return Flag::StringFlag("custom_actions")
      .Help(
          "Serialized JSON of an array of custom action objects "
          "(in the same format as custom action config JSON "
          "files). For use within --config preset config files; "
          "prefer --custom_action_config to specify a custom "
          "config file on the command line. Actions in this flag "
          "are combined with actions in --custom_action_config.");
}

}  // namespace

Result<CustomActionConfig> ParseCustomActionFlags(
    std::vector<std::string>& args) {
  CustomActionConfig actions;
  std::vector<std::string> custom_action_config;

  const Flag custom_action_config_flag = CustomActionConfigFlag().Setter(
      [&custom_action_config](absl::string_view arg) -> Result<void> {
        if (!arg.empty() && (arg == "unset" || arg == "\"unset\"")) {
          custom_action_config.push_back(DefaultCustomActionConfig());
        } else if (!arg.empty() && !FileExists(std::string(arg))) {
          return CF_ERRF("custom_action_config file \"{}\" does not exist.",
                         arg);
        } else {
          custom_action_config.emplace_back(arg);
        }
        return {};
      });

  const Flag custom_actions_flag = CustomActionsFlag().Setter(
      [&actions](absl::string_view arg) -> Result<void> {
        // Load the custom action from the --config preset file.
        if (arg == "unset" || arg == "\"unset\"") {
          actions.AddEmptyJsonCustomActionConfigs();
          return {};
        }
        const Json::Value custom_action_array = CF_EXPECT(
            ParseJson(arg), "Could not read custom actions config flag");
        CF_EXPECT(actions.AddJsonCustomActionConfigs(custom_action_array));
        return {};
      });

  CF_EXPECT(
      ConsumeFlags({custom_action_config_flag, custom_actions_flag}, args));
  if (custom_action_config.empty()) {
    // no custom action flag input
    custom_action_config.push_back(DefaultCustomActionConfig());
  }
  for (const std::string& config : custom_action_config) {
    if (!config.empty()) {
      const std::string config_contents = CF_EXPECT(ReadFileContents(config));
      const Json::Value custom_action_array =
          CF_EXPECT(ParseJson(config_contents));
      CF_EXPECTF(actions.AddJsonCustomActionConfigs(custom_action_array),
                 "Failed to parse config at \"{}\"", config);
    } else {
      actions.AddEmptyJsonCustomActionConfigs();
    }
  }
  return actions;
}

void WriteCustomActionFlagsHelpXml(std::ostream& out) {
  WriteGflagsCompatXml({CustomActionConfigFlag(), CustomActionsFlag()}, out);
}

}  // namespace cuttlefish
