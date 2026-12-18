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
#pragma once

#include <ostream>
#include <string>
#include <vector>

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<CuttlefishConfig::TouchpadConfig> ParseTouchpadConfig(
    const std::string& flag);

Result<std::vector<CuttlefishConfig::TouchpadConfig>>
ParseTouchpadConfigsFromArgs(std::vector<std::string>& args);

void WriteTouchpadFlagsHelpXml(std::ostream& out);

// Precedence: explicit CLI > explicit --config > guest_config > implicit
// preset.
std::vector<CuttlefishConfig::TouchpadConfig> ResolveTouchpadConfigs(
    const std::vector<CuttlefishConfig::TouchpadConfig>& cli_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& preset_touchpads,
    const std::vector<CuttlefishConfig::TouchpadConfig>& guest_touchpads,
    bool explicit_config_preset);

}  // namespace cuttlefish
