/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/flags/touchpad.h"

#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

Flag TouchpadFlag() {
  return Flag::StringFlag("touchpad")
      .Help(
          "Comma separated key=value pairs of touchpad properties. Supported "
          "properties:\n"
          " 'width': required, width of the touchpad in pixels\n"
          " 'height': required, height of the touchpad in pixels\n"
          " 'type': optional, 'touchpad' or 'touch_navigation' (default "
          "'touchpad')\n"
          ". Example usage: \n"
          "--touchpad=width=640,height=480\n");
}

}  // namespace

Result<CuttlefishConfig::TouchpadConfig> ParseTouchpadConfig(
    const std::string& flag) {
  CF_EXPECT(!flag.empty(), "Touchpad configuration empty");

  std::unordered_map<std::string, std::string> props;
  for (absl::string_view pair : absl::StrSplit(flag, ',')) {
    const std::vector<absl::string_view> keyvalue = absl::StrSplit(pair, '=');
    CF_EXPECT_EQ(keyvalue.size(), 2,
                 "Invalid touchpad flag key-value: \"" << flag << "\"");
    absl::string_view prop_key = keyvalue[0];
    absl::string_view prop_val = keyvalue[1];
    props.emplace(prop_key, prop_val);
  }

  CF_EXPECTF(Contains(props, "width"),
             "Touchpad configuration missing 'width' in \"{}\"", flag);
  CF_EXPECTF(Contains(props, "height"),
             "Touchpad configuration missing 'height' in \"{}\"", flag);

  CuttlefishConfig::TouchpadConfig config = {};
  CF_EXPECTF(absl::SimpleAtoi(props["width"], &config.width),
             "Touchpad configuration invalid 'width' in \"{}\"", flag);
  CF_EXPECTF(absl::SimpleAtoi(props["height"], &config.height),
             "Touchpad configuration invalid 'height' in \"{}\"", flag);
  for (const auto& [k, v] : props) {
    if (k == "width" || k == "height") {
      continue;
    } else if (k == "type") {
      if (v == "touchpad") {
        config.type = CuttlefishConfig::TouchpadConfig::Type::kTouchpad;
      } else if (v == "touch_navigation") {
        config.type = CuttlefishConfig::TouchpadConfig::Type::kTouchNavigation;
      } else {
        return CF_ERR("Touchpad configuration invalid 'type' \""
                      << v << "\" in \"" << flag << "\"");
      }
    } else {
      return CF_ERR("Touchpad configuration unknown property '"
                    << k << "' in \"" << flag << "\"");
    }
  }

  return config;
}

Result<std::vector<CuttlefishConfig::TouchpadConfig>>
ParseTouchpadConfigsFromArgs(std::vector<std::string>& args) {
  std::vector<std::string> repeated_touchpad_flag_values;

  const std::vector<Flag> touchpad_flags = {
      TouchpadFlag().Setter([&](absl::string_view arg) -> Result<void> {
        repeated_touchpad_flag_values.emplace_back(arg);
        return {};
      }),
  };

  CF_EXPECT(ConsumeFlags(touchpad_flags, args),
            "Failed to parse touchpad flags.");

  std::vector<CuttlefishConfig::TouchpadConfig> touchpad_configs;

  for (const std::string& touchpad_params : repeated_touchpad_flag_values) {
    auto touchpad = CF_EXPECT(ParseTouchpadConfig(touchpad_params));
    touchpad_configs.push_back(touchpad);
  }

  return touchpad_configs;
}

void WriteTouchpadFlagsHelpXml(std::ostream& out) {
  WriteGflagsCompatXml(TouchpadFlag(), out);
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
