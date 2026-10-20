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

#include "cuttlefish/host/commands/assemble_cvd/dice_handover.h"

#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "fmt/format.h"

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

std::string ResolveAgainstSystemImageDir(std::string_view path,
                                         std::string_view system_image_dir) {
  if (path.starts_with('/') || system_image_dir.empty()) {
    return std::string(path);
  }
  if (system_image_dir.ends_with('/')) {
    return absl::StrCat(system_image_dir, path);
  }
  return absl::StrCat(system_image_dir, "/", path);
}

}  // namespace

Result<std::optional<DiceHandoverCrosvmArgs>> ResolveDiceHandoverCrosvmArgs(
    std::string_view dice_handover,
    const std::optional<OpenDiceConfig>& guest_open_dice,
    std::string_view system_image_dir,
    std::string_view existing_crosvm_file_backed_mapping,
    std::string_view existing_crosvm_acpi_table,
    std::string_view existing_crosvm_device_tree_overlay) {
  if (dice_handover.empty()) {
    return std::nullopt;
  }

  CF_EXPECT(guest_open_dice.has_value(),
            "--dice_handover is set, but guest config has no "
            "open_dice section");
  CF_EXPECT(existing_crosvm_file_backed_mapping.empty(),
            "--dice_handover conflicts with "
            "--crosvm_file_backed_mapping");

  const OpenDiceConfig& open_dice = *guest_open_dice;
  const std::string resolved_handover =
      ResolveAgainstSystemImageDir(dice_handover, system_image_dir);
  DiceHandoverCrosvmArgs args{
      .file_backed_mapping =
          fmt::format("path={},addr={},size={}", resolved_handover,
                      open_dice.memory_addr, open_dice.memory_size),
  };

  if (open_dice.acpi_table.has_value()) {
    CF_EXPECT(existing_crosvm_acpi_table.empty(),
              "--dice_handover conflicts with --crosvm_acpi_table");
    args.acpi_table =
        ResolveAgainstSystemImageDir(*open_dice.acpi_table, system_image_dir);
  } else if (open_dice.device_tree_overlay.has_value()) {
    CF_EXPECT(existing_crosvm_device_tree_overlay.empty(),
              "--dice_handover conflicts with --crosvm_device_tree_overlay");
    args.device_tree_overlay = ResolveAgainstSystemImageDir(
        *open_dice.device_tree_overlay, system_image_dir);
  } else {
    return CF_ERR(
        "guest config open_dice must specify acpi_table or "
        "device_tree_overlay");
  }

  return args;
}

}  // namespace cuttlefish
