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

#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::Eq;
using ::testing::Optional;

TEST(DiceHandoverTest, EmptyHandoverEmitsNoArgs) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs(
          /*dice_handover=*/"", guest_dice, "/sys/img",
          /*existing_crosvm_file_backed_mapping=*/
          "path=/other,addr=0x1,size=0x1",
          /*existing_crosvm_acpi_table=*/"/other/acpi",
          /*existing_crosvm_device_tree_overlay=*/"");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(*result, std::nullopt);
}

TEST(DiceHandoverTest, RelativePathsWithAcpiTable) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice, "/sys/img", "",
                                    "", "");
  ASSERT_THAT(result, IsOk());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->file_backed_mapping,
            "path=/sys/img/dice_handover,addr=0x9D1C3000,size=0x10000");
  EXPECT_THAT((*result)->acpi_table,
              Optional(Eq("/sys/img/acpi_table_dice.img")));
  EXPECT_EQ((*result)->device_tree_overlay, std::nullopt);
}

TEST(DiceHandoverTest, AbsolutePathsWithDeviceTreeOverlay) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .device_tree_overlay = "/abs/device_tree_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("/abs/dice_handover", guest_dice,
                                    "/sys/img", "", "", "");
  ASSERT_THAT(result, IsOk());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->file_backed_mapping,
            "path=/abs/dice_handover,addr=0x9D1C3000,size=0x10000");
  EXPECT_EQ((*result)->acpi_table, std::nullopt);
  EXPECT_THAT((*result)->device_tree_overlay,
              Optional(Eq("/abs/device_tree_dice.img")));
}

TEST(DiceHandoverTest, MissingGuestConfigFails) {
  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs("dice_handover", std::nullopt,
                                            "/sys/img", "", "", ""),
              IsError());
}

TEST(DiceHandoverTest, ConflictsWithExistingFileBackedMapping) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .acpi_table = "acpi_table_dice.img",
  };

  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs(
                  "dice_handover", guest_dice, "/sys/img",
                  "path=/other,addr=0x1000,size=0x1000", "", ""),
              IsError());
}

TEST(DiceHandoverTest, ConflictsWithExistingAcpiTable) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .acpi_table = "acpi_table_dice.img",
  };

  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                            "/sys/img", "", "/other/acpi", ""),
              IsError());
}

TEST(DiceHandoverTest, ConflictsWithExistingDeviceTreeOverlay) {
  const OpenDiceConfig guest_dice{
      .memory_addr = "0x9D1C3000",
      .memory_size = "0x10000",
      .device_tree_overlay = "device_tree_dice.img",
  };

  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                            "/sys/img", "", "", "/other/dtbo"),
              IsError());
}

}  // namespace
}  // namespace cuttlefish
