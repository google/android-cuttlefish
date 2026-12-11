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

#include "cuttlefish/host/libs/config/display.h"

#include <optional>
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
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

static constexpr char kDisplay0FlagName[] = "display0";
static constexpr char kDisplay1FlagName[] = "display1";
static constexpr char kDisplay2FlagName[] = "display2";
static constexpr char kDisplay3FlagName[] = "display3";

Flag DisplayFlag() { return Flag::StringFlag(kDisplayFlag).Help(kDisplayHelp); }

}  // namespace

Result<std::optional<CuttlefishConfig::DisplayConfig>> ParseDisplayConfig(
    const std::string& flag) {
  if (flag.empty()) {
    return std::nullopt;
  }

  std::unordered_map<std::string, std::string> props;

  for (absl::string_view pair : absl::StrSplit(flag, ',')) {
    const std::vector<absl::string_view> keyvalue = absl::StrSplit(pair, '=');
    CF_EXPECT_EQ(keyvalue.size(), 2,
                 "Invalid display flag key-value: \"" << flag << "\"");
    absl::string_view prop_key = keyvalue[0];
    absl::string_view prop_val = keyvalue[1];
    props.emplace(prop_key, prop_val);
  }

  CF_EXPECT(Contains(props, "width"),
            "Display configuration missing 'width' in \"" << flag << "\"");
  CF_EXPECT(Contains(props, "height"),
            "Display configuration missing 'height' in \"" << flag << "\"");

  int display_width;
  CF_EXPECT(absl::SimpleAtoi(props["width"], &display_width),
            "Display configuration invalid 'width' in \"" << flag << "\"");

  int display_height;
  CF_EXPECT(absl::SimpleAtoi(props["height"], &display_height),
            "Display configuration invalid 'height' in \"" << flag << "\"");

  int display_dpi = CF_DEFAULTS_DISPLAY_DPI;
  auto display_dpi_it = props.find("dpi");
  if (display_dpi_it != props.end()) {
    CF_EXPECT(absl::SimpleAtoi(display_dpi_it->second, &display_dpi),
              "Display configuration invalid 'dpi' in \"" << flag << "\"");
  }

  int display_refresh_rate_hz = CF_DEFAULTS_DISPLAY_REFRESH_RATE;
  auto display_refresh_rate_hz_it = props.find("refresh_rate_hz");
  if (display_refresh_rate_hz_it != props.end()) {
    CF_EXPECT(absl::SimpleAtoi(display_refresh_rate_hz_it->second,
                               &display_refresh_rate_hz),
              "Display configuration invalid 'refresh_rate_hz' in \"" << flag
                                                                      << "\"");
  }

  std::string display_overlays = "";
  auto overlays_it = props.find("overlays");
  if (overlays_it != props.end()) {
    display_overlays = overlays_it->second;
  }

  return CuttlefishConfig::DisplayConfig{
      .width = display_width,
      .height = display_height,
      .dpi = display_dpi,
      .refresh_rate_hz = display_refresh_rate_hz,
      .overlays = display_overlays,
  };
}

Result<std::vector<CuttlefishConfig::DisplayConfig>>
ParseDisplayConfigsFromArgs(std::vector<std::string>& args) {
  std::string display0_flag_value;
  std::string display1_flag_value;
  std::string display2_flag_value;
  std::string display3_flag_value;
  std::vector<std::string> repeated_display_flag_values;

  const std::vector<Flag> display_flags = {
      GflagsCompatFlag(kDisplay0FlagName, display0_flag_value)
          .Help(kDisplayHelp),
      GflagsCompatFlag(kDisplay1FlagName, display1_flag_value)
          .Help(kDisplayHelp),
      GflagsCompatFlag(kDisplay2FlagName, display2_flag_value)
          .Help(kDisplayHelp),
      GflagsCompatFlag(kDisplay3FlagName, display3_flag_value)
          .Help(kDisplayHelp),
      DisplayFlag().Setter([&](absl::string_view arg) -> Result<void> {
        repeated_display_flag_values.emplace_back(arg);
        return {};
      }),
  };

  CF_EXPECT(ConsumeFlags(display_flags, args),
            "Failed to parse display flags.");

  std::vector<CuttlefishConfig::DisplayConfig> displays_configs;

  auto display0 = CF_EXPECT(ParseDisplayConfig(display0_flag_value));
  if (display0) {
    displays_configs.push_back(*display0);
  }
  auto display1 = CF_EXPECT(ParseDisplayConfig(display1_flag_value));
  if (display1) {
    displays_configs.push_back(*display1);
  }
  auto display2 = CF_EXPECT(ParseDisplayConfig(display2_flag_value));
  if (display2) {
    displays_configs.push_back(*display2);
  }
  auto display3 = CF_EXPECT(ParseDisplayConfig(display3_flag_value));
  if (display3) {
    displays_configs.push_back(*display3);
  }

  for (const std::string& display_params : repeated_display_flag_values) {
    auto display = CF_EXPECT(ParseDisplayConfig(display_params));
    if (display) {
      displays_configs.push_back(*display);
    }
  }

  return displays_configs;
}

void WriteDisplayFlagsHelpXml(std::ostream& out) {
  WriteGflagsCompatXml(DisplayFlag(), out);
}

}  // namespace cuttlefish
