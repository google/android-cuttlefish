//
// Copyright (C) 2026 The Android Open Source Project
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
#include <string_view>

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

struct DiceHandoverCrosvmArgs {
  std::string file_backed_mapping;
  std::optional<std::string> acpi_table;
  std::optional<std::string> device_tree_overlay;
};

// Assembles crosvm arguments for a DICE handover from the guest config.
// Returns std::nullopt when dice_handover is empty.
Result<std::optional<DiceHandoverCrosvmArgs>> ResolveDiceHandoverCrosvmArgs(
    std::string_view dice_handover,
    const std::optional<OpenDiceConfig>& guest_open_dice,
    std::string_view system_image_dir,
    std::string_view existing_crosvm_file_backed_mapping,
    std::string_view existing_crosvm_acpi_table,
    std::string_view existing_crosvm_device_tree_overlay);

}  // namespace cuttlefish
