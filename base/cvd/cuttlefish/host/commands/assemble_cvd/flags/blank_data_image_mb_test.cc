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

#include "cuttlefish/host/commands/assemble_cvd/flags/blank_data_image_mb.h"

#include <vector>

#include "gflags/gflags.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {
namespace {

TEST(BlankDataImageMbFlagTest, MultiInstanceDefaultsUseFlagDefault) {
  const gflags::FlagSaver saver;
  const std::vector<GuestConfig> guest_configs(2);

  const BlankDataImageMbFlag flag =
      CF_ASSERT(BlankDataImageMbFlag::FromGlobalGflags(guest_configs));
  EXPECT_EQ(flag.ForIndex(0), 8192);
  EXPECT_EQ(flag.ForIndex(1), 8192);
  EXPECT_TRUE(flag.IsDefault());
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_TRUE(flag.IsDefaultForIndex(1));
}

TEST(BlankDataImageMbFlagTest, MultiInstanceUsesGuestConfigWhenDefault) {
  const gflags::FlagSaver saver;
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[1].blank_data_image_mb = 16384;

  const BlankDataImageMbFlag flag =
      CF_ASSERT(BlankDataImageMbFlag::FromGlobalGflags(guest_configs));
  EXPECT_EQ(flag.ForIndex(0), 8192);
  EXPECT_EQ(flag.ForIndex(1), 16384);
}

TEST(BlankDataImageMbFlagTest, ExplicitSingleValueOverridesAllInstances) {
  const gflags::FlagSaver saver;
  ASSERT_FALSE(
      gflags::SetCommandLineOption("blank_data_image_mb", "4096").empty());
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[0].blank_data_image_mb = 16384;
  guest_configs[1].blank_data_image_mb = 16384;

  const BlankDataImageMbFlag flag =
      CF_ASSERT(BlankDataImageMbFlag::FromGlobalGflags(guest_configs));
  EXPECT_EQ(flag.ForIndex(0), 4096);
  EXPECT_EQ(flag.ForIndex(1), 4096);
  EXPECT_FALSE(flag.IsDefault());
  EXPECT_FALSE(flag.IsDefaultForIndex(0));
  EXPECT_FALSE(flag.IsDefaultForIndex(1));
}

TEST(BlankDataImageMbFlagTest, UnsetEntryFallsBackToGuestConfigOrDefault) {
  const gflags::FlagSaver saver;
  ASSERT_FALSE(gflags::SetCommandLineOption("blank_data_image_mb", "unset,2048")
                   .empty());
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[0].blank_data_image_mb = 16384;
  guest_configs[1].blank_data_image_mb = 16384;

  const BlankDataImageMbFlag flag =
      CF_ASSERT(BlankDataImageMbFlag::FromGlobalGflags(guest_configs));
  EXPECT_EQ(flag.ForIndex(0), 16384);
  EXPECT_EQ(flag.ForIndex(1), 2048);
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_FALSE(flag.IsDefaultForIndex(1));
}

TEST(BlankDataImageMbFlagTest, PartialFlagListFallsBackToFirstEntry) {
  const gflags::FlagSaver saver;
  ASSERT_FALSE(gflags::SetCommandLineOption("blank_data_image_mb", "unset,2048")
                   .empty());
  std::vector<GuestConfig> guest_configs(3);
  guest_configs[0].blank_data_image_mb = 16384;
  guest_configs[1].blank_data_image_mb = 16384;
  guest_configs[2].blank_data_image_mb = 4096;

  const BlankDataImageMbFlag flag =
      CF_ASSERT(BlankDataImageMbFlag::FromGlobalGflags(guest_configs));
  EXPECT_EQ(flag.ForIndex(0), 16384);
  EXPECT_EQ(flag.ForIndex(1), 2048);
  EXPECT_EQ(flag.ForIndex(2), 4096);
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_FALSE(flag.IsDefaultForIndex(1));
  EXPECT_TRUE(flag.IsDefaultForIndex(2));
}

}  // namespace
}  // namespace cuttlefish
