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

#include <vector>

#include "gflags/gflags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/enable_vhal_proxy_server.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_sdcard.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/x_res.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/y_res.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/apply_config_flags.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

Result<ArgsWithAppliedConfig> DefaultAppliedArgs() {
  const gflags::FlagSaver saver;
  CF_EXPECT(!gflags::SetCommandLineOption("system_image_dir", "/nonexistent")
                 .empty());
  const SystemImageDirFlag sys_dir =
      CF_EXPECT(SystemImageDirFlag::FromGlobalGflags());
  return ApplyConfigFlags(sys_dir, {});
}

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

TEST(PerInstanceUnsetFlagsTest, MemoryMbGuestConfigOverridesDefault) {
  gflags::FlagSaver saver;
  gflags::SetCommandLineOption("memory_mb", "unset,2048");
  std::vector<GuestConfig> guests(3);
  guests[0].memory_mb = 1536;
  guests[1].memory_mb = 1536;
  guests[2].memory_mb = 6144;

  auto flag = MemoryMbFlag::FromGlobalGflags(guests);
  ASSERT_THAT(flag, IsOk());
  EXPECT_EQ(flag->ForIndex(0), 1536);
  EXPECT_EQ(flag->ForIndex(1), 2048);
  EXPECT_EQ(flag->ForIndex(2), 6144);
}

TEST(PerInstanceUnsetFlagsTest, UseSdcardPerInstanceUnset) {
  gflags::FlagSaver saver;
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  gflags::SetCommandLineOption("use_sdcard", "unset,false");

  auto flag = UseSdcardFlag::FromGlobalGflags({}, applied);
  ASSERT_THAT(flag, IsOk());
  EXPECT_TRUE(flag->ForIndex(0));
  EXPECT_TRUE(flag->IsDefaultForIndex(0));
  EXPECT_FALSE(flag->ForIndex(1));
  EXPECT_FALSE(flag->IsDefaultForIndex(1));
}

TEST(PerInstanceUnsetFlagsTest, UseSdcardSingleExplicitAppliesToAllInstances) {
  gflags::FlagSaver saver;
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  gflags::SetCommandLineOption("use_sdcard", "false");

  auto flag = UseSdcardFlag::FromGlobalGflags({}, applied);
  ASSERT_THAT(flag, IsOk());
  EXPECT_FALSE(flag->ForIndex(0));
  EXPECT_FALSE(flag->IsDefaultForIndex(0));
  EXPECT_FALSE(flag->ForIndex(1));
  EXPECT_FALSE(flag->IsDefaultForIndex(1));
}

TEST(PerInstanceUnsetFlagsTest, EnableVhalAndXyResPerInstanceUnset) {
  gflags::FlagSaver saver;
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  gflags::SetCommandLineOption("enable_vhal_proxy_server", "true,unset");
  gflags::SetCommandLineOption("x_res", "800,unset");
  gflags::SetCommandLineOption("y_res", "600,unset");

  std::vector<GuestConfig> guests(2);
  guests[0].vhal_proxy_server_enabled = false;
  guests[1].vhal_proxy_server_enabled = true;

  auto vhal = EnableVhalProxyServerFlag::FromGlobalGflags(guests, applied);
  ASSERT_THAT(vhal, IsOk());
  EXPECT_TRUE(vhal->ForIndex(0));
  EXPECT_FALSE(vhal->IsDefaultForIndex(0));
  EXPECT_TRUE(vhal->ForIndex(1));
  EXPECT_TRUE(vhal->IsDefaultForIndex(1));

  auto x_res = XResFlag::FromGlobalGflags();
  auto y_res = YResFlag::FromGlobalGflags();
  ASSERT_THAT(x_res, IsOk());
  ASSERT_THAT(y_res, IsOk());
  EXPECT_EQ(x_res->ForIndex(0), 800);
  EXPECT_FALSE(x_res->IsDefaultForIndex(0));
  EXPECT_EQ(x_res->ForIndex(1), 0);
  EXPECT_TRUE(x_res->IsDefaultForIndex(1));
  EXPECT_EQ(y_res->ForIndex(0), 600);
  EXPECT_FALSE(y_res->IsDefaultForIndex(0));
  EXPECT_EQ(y_res->ForIndex(1), 0);
  EXPECT_TRUE(y_res->IsDefaultForIndex(1));
}

}  // namespace
}  // namespace cuttlefish
