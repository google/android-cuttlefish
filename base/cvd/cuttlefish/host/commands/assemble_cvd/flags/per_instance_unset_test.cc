/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include "gflags/gflags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_sdcard.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

TEST(PerInstanceUnsetFlagsTest, MemoryMbPerInstanceUnset) {
  gflags::FlagSaver saver;
  gflags::SetCommandLineOptionWithMode("memory_mb", "4096",
                                       gflags::SET_FLAGS_DEFAULT);
  gflags::SetCommandLineOption("memory_mb", "16384,unset");

  auto flag = MemoryMbFlag::FromGlobalGflags({});
  ASSERT_THAT(flag, IsOk());
  EXPECT_EQ(flag->ForIndex(0), 16384);
  EXPECT_FALSE(flag->IsDefaultForIndex(0));
  EXPECT_EQ(flag->ForIndex(1), 4096);
  EXPECT_TRUE(flag->IsDefaultForIndex(1));
}

TEST(PerInstanceUnsetFlagsTest, MemoryMbSingleExplicitAppliesToAllInstances) {
  gflags::FlagSaver saver;
  gflags::SetCommandLineOptionWithMode("memory_mb", "4096,4096",
                                       gflags::SET_FLAGS_DEFAULT);
  gflags::SetCommandLineOption("memory_mb", "9192");

  auto flag = MemoryMbFlag::FromGlobalGflags({});
  ASSERT_THAT(flag, IsOk());
  EXPECT_EQ(flag->ForIndex(0), 9192);
  EXPECT_FALSE(flag->IsDefaultForIndex(0));
  EXPECT_EQ(flag->ForIndex(1), 9192);
  EXPECT_FALSE(flag->IsDefaultForIndex(1));
}

TEST(PerInstanceUnsetFlagsTest, UseSdcardPerInstanceUnset) {
  gflags::FlagSaver saver;
  gflags::SetCommandLineOption("use_sdcard", "unset,false");

  auto flag = UseSdcardFlag::FromGlobalGflags();
  ASSERT_THAT(flag, IsOk());
  EXPECT_TRUE(flag->ForIndex(0));
  EXPECT_TRUE(flag->IsDefaultForIndex(0));
  EXPECT_FALSE(flag->ForIndex(1));
  EXPECT_FALSE(flag->IsDefaultForIndex(1));
}

TEST(PerInstanceUnsetFlagsTest, UseSdcardSingleExplicitAppliesToAllInstances) {
  gflags::FlagSaver saver;
  gflags::SetCommandLineOption("use_sdcard", "false");

  auto flag = UseSdcardFlag::FromGlobalGflags();
  ASSERT_THAT(flag, IsOk());
  EXPECT_FALSE(flag->ForIndex(0));
  EXPECT_FALSE(flag->IsDefaultForIndex(0));
  EXPECT_FALSE(flag->ForIndex(1));
  EXPECT_FALSE(flag->IsDefaultForIndex(1));
}

}  // namespace
}  // namespace cuttlefish
