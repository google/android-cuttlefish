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

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "absl/types/span.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

struct DisplayConfigInputs {
  absl::Span<const CuttlefishConfig::DisplayConfig> proto_displays;
  absl::Span<const CuttlefishConfig::DisplayConfig> cli_displays;
  absl::Span<const CuttlefishConfig::DisplayConfig> preset_displays;
  absl::Span<const CuttlefishConfig::DisplayConfig> guest_displays;
  bool explicit_config_preset = false;
  bool explicit_config_xy_res = false;
  bool explicit_xy_res = false;
  std::optional<CuttlefishConfig::DisplayConfig> fallback_xy_res;
};

// Resolves per-instance displays with precedence:
// explicit CLI --displays_{bin,text}proto > explicit CLI
// --display/--display0..3 > explicit CLI --x_res/--y_res > explicit CLI
// --config preset > guest_config > implicit preset (from android-info.txt) >
// fallback x_res/y_res.
std::vector<CuttlefishConfig::DisplayConfig> ResolveDisplayConfigs(
    const DisplayConfigInputs& inputs);

class DisplaysConfigsFragment : public ConfigFragment {
 public:
  explicit DisplaysConfigsFragment(
      std::vector<CuttlefishConfig::DisplayConfig> configs);

  std::string Name() const override;
  Json::Value Serialize() const override;
  bool Deserialize(const Json::Value& json) override;

 private:
  static constexpr char kDisplayConfigs[] = "display_configs";
  static constexpr char kXRes[] = "x_res";
  static constexpr char kYRes[] = "y_res";
  static constexpr char kDpi[] = "dpi";
  static constexpr char kRefreshRateHz[] = "refresh_rate_hz";
  static constexpr char kOverlays[] = "overlays";

  std::vector<CuttlefishConfig::DisplayConfig> configs_;
};

}  // namespace cuttlefish
