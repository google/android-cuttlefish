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

#include <sys/stat.h>

#include <cstddef>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "android-base/file.h"
#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Optional;

class DiceHandoverTest : public ::testing::Test {
 protected:
  void SetUp() override { system_image_dir_ = temp_dir_.path; }

  std::string CreateImageFile(std::string_view relative_path) {
    std::string path = absl::StrCat(system_image_dir_, "/", relative_path);
    for (size_t i = system_image_dir_.size() + 1; i < path.size(); ++i) {
      if (path[i] == '/') {
        mkdir(path.substr(0, i).c_str(), 0755);
      }
    }
    std::ofstream(path) << "not empty";
    return path;
  }

  TemporaryDir temp_dir_;
  std::string system_image_dir_;
};

TEST_F(DiceHandoverTest, EmptyHandoverEmitsNoArgs) {
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs(
          /*dice_handover=*/"", guest_dice, system_image_dir_,
          /*existing_crosvm_file_backed_mapping=*/
          "path=/other,addr=0x1,size=0x1",
          /*existing_crosvm_acpi_table=*/"/other/acpi",
          /*existing_crosvm_device_tree_overlay=*/"");
  ASSERT_THAT(result, IsOk());
  EXPECT_EQ(*result, std::nullopt);
}

TEST_F(DiceHandoverTest, RelativePathsWithAcpiTable) {
  const std::string expected_handover = CreateImageFile("dice_handover");
  const std::string expected_acpi = CreateImageFile("acpi_table_dice.img");
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  ASSERT_THAT(result, IsOk());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->file_backed_mapping,
            absl::StrCat("path=", expected_handover,
                         ",addr=0x9d1c3000,size=0x10000"));
  EXPECT_THAT((*result)->acpi_table, Optional(Eq(expected_acpi)));
  EXPECT_EQ((*result)->device_tree_overlay, std::nullopt);
}

TEST_F(DiceHandoverTest, AbsolutePathsWithDeviceTreeOverlay) {
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .device_tree_overlay = "/abs/device_tree_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("/abs/dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  ASSERT_THAT(result, IsOk());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->file_backed_mapping,
            "path=/abs/dice_handover,addr=0x9d1c3000,size=0x10000");
  EXPECT_EQ((*result)->acpi_table, std::nullopt);
  EXPECT_THAT((*result)->device_tree_overlay,
              Optional(Eq("/abs/device_tree_dice.img")));
}

TEST_F(DiceHandoverTest, ZeroMemoryAddrFormatsWithHexPrefix) {
  const std::string expected_handover = CreateImageFile("dice_handover");
  CreateImageFile("acpi_table_dice.img");
  const OpenDiceConfig guest_dice{
      .memory_addr = 0,
      .memory_size = 0x1000,
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  ASSERT_THAT(result, IsOk());
  ASSERT_TRUE(result->has_value());
  EXPECT_EQ((*result)->file_backed_mapping,
            absl::StrCat("path=", expected_handover, ",addr=0x0,size=0x1000"));
}

TEST_F(DiceHandoverTest, MissingGuestConfigFails) {
  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs("dice_handover", std::nullopt,
                                            system_image_dir_, "", "", ""),
              IsErrorAndMessage(HasSubstr("open_dice")));
}

TEST_F(DiceHandoverTest, ConflictsWithExistingFileBackedMapping) {
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  EXPECT_THAT(ResolveDiceHandoverCrosvmArgs(
                  "dice_handover", guest_dice, system_image_dir_,
                  "path=/other,addr=0x1000,size=0x1000", "", ""),
              IsErrorAndMessage(
                  HasSubstr("conflicts with --crosvm_file_backed_mapping")));
}

TEST_F(DiceHandoverTest, ConflictsWithExistingAcpiTable) {
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  EXPECT_THAT(
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "/other/acpi", ""),
      IsErrorAndMessage(HasSubstr("conflicts with --crosvm_acpi_table")));
}

TEST_F(DiceHandoverTest, ConflictsWithExistingDeviceTreeOverlay) {
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .device_tree_overlay = "device_tree_dice.img",
  };

  EXPECT_THAT(
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "/other/dtbo"),
      IsErrorAndMessage(
          HasSubstr("conflicts with --crosvm_device_tree_overlay")));
}

TEST_F(DiceHandoverTest, MissingRelativeHandoverFails) {
  const std::string resolved =
      absl::StrCat(system_image_dir_, "/dice_handover");
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  EXPECT_THAT(result, IsErrorAndMessage(HasSubstr("--dice_handover")));
  EXPECT_THAT(result, IsErrorAndMessage(HasSubstr(resolved)));
}

TEST_F(DiceHandoverTest, MissingRelativeAcpiTableFails) {
  CreateImageFile("dice_handover");
  const std::string resolved =
      absl::StrCat(system_image_dir_, "/acpi_table_dice.img");
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .acpi_table = "acpi_table_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  EXPECT_THAT(result, IsErrorAndMessage(HasSubstr("open_dice.acpi_table")));
  EXPECT_THAT(result, IsErrorAndMessage(HasSubstr(resolved)));
}

TEST_F(DiceHandoverTest, MissingRelativeDeviceTreeOverlayFails) {
  CreateImageFile("dice_handover");
  const std::string resolved =
      absl::StrCat(system_image_dir_, "/device_tree_dice.img");
  const OpenDiceConfig guest_dice{
      .memory_addr = 0x9D1C3000,
      .memory_size = 0x10000,
      .device_tree_overlay = "device_tree_dice.img",
  };

  const Result<std::optional<DiceHandoverCrosvmArgs>> result =
      ResolveDiceHandoverCrosvmArgs("dice_handover", guest_dice,
                                    system_image_dir_, "", "", "");
  EXPECT_THAT(result,
              IsErrorAndMessage(HasSubstr("open_dice.device_tree_overlay")));
  EXPECT_THAT(result, IsErrorAndMessage(HasSubstr(resolved)));
}

}  // namespace
}  // namespace cuttlefish
