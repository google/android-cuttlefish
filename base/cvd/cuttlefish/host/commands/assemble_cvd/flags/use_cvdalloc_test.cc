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
#include "cuttlefish/host/commands/assemble_cvd/flags/use_cvdalloc.h"

#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "gflags/gflags.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/defaults/defaults.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {
namespace {

std::vector<GuestConfig> MakeGuestConfigs(
    std::initializer_list<DeviceType> types) {
  std::vector<GuestConfig> configs;
  configs.reserve(types.size());
  for (DeviceType type : types) {
    GuestConfig config;
    config.device_type = type;
    configs.push_back(config);
  }
  return configs;
}

class UseCvdallocFlagTest : public ::testing::Test {
 protected:
  gflags::FlagSaver flag_saver_;

  Defaults DefaultsWithCvdalloc(bool enabled) {
    return Defaults(std::map<std::string, std::string, std::less<void>>{
        {"use_cvdalloc", enabled ? "true" : "false"}});
  }
};

TEST_F(UseCvdallocFlagTest, PhoneAllowedByDefaultWhenHostDefaultTrue) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Phone})));

  EXPECT_TRUE(flag.ForIndex(0));
  EXPECT_TRUE(flag.IsDefault());
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
}

TEST_F(UseCvdallocFlagTest, PhoneDisabledWhenHostDefaultFalse) {
  const Defaults defaults = DefaultsWithCvdalloc(false);
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Phone})));

  EXPECT_FALSE(flag.ForIndex(0));
  EXPECT_TRUE(flag.IsDefault());
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
}

TEST_F(UseCvdallocFlagTest, NonPhoneDisabledByDefaultEvenWhenHostDefaultTrue) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Auto, DeviceType::Wear,
                                  DeviceType::Unknown})));

  EXPECT_FALSE(flag.ForIndex(0));
  EXPECT_FALSE(flag.ForIndex(1));
  EXPECT_FALSE(flag.ForIndex(2));
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_TRUE(flag.IsDefaultForIndex(1));
  EXPECT_TRUE(flag.IsDefaultForIndex(2));
}

TEST_F(UseCvdallocFlagTest, ExplicitTrueOverridesAllowlist) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  gflags::SetCommandLineOption("use_cvdalloc", "true");
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Auto, DeviceType::Unknown})));

  EXPECT_TRUE(flag.ForIndex(0));
  EXPECT_TRUE(flag.ForIndex(1));
  EXPECT_FALSE(flag.IsDefault());
  EXPECT_FALSE(flag.IsDefaultForIndex(0));
  EXPECT_FALSE(flag.IsDefaultForIndex(1));
}

TEST_F(UseCvdallocFlagTest, ExplicitFalseOverridesPhoneDefault) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  gflags::SetCommandLineOption("use_cvdalloc", "false");
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Phone})));

  EXPECT_FALSE(flag.ForIndex(0));
  EXPECT_FALSE(flag.IsDefault());
  EXPECT_FALSE(flag.IsDefaultForIndex(0));
}

TEST_F(UseCvdallocFlagTest, MixedInstancesApplyAllowlistPerInstance) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Auto, DeviceType::Phone})));

  EXPECT_FALSE(flag.ForIndex(0));
  EXPECT_TRUE(flag.ForIndex(1));
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_TRUE(flag.IsDefaultForIndex(1));
}

TEST_F(UseCvdallocFlagTest, PerInstanceExplicitAndUnset) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  gflags::SetCommandLineOption("use_cvdalloc", "true,unset");
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Auto, DeviceType::Auto})));

  EXPECT_TRUE(flag.ForIndex(0));
  EXPECT_FALSE(flag.ForIndex(1));
  EXPECT_FALSE(flag.IsDefault());
  EXPECT_FALSE(flag.IsDefaultForIndex(0));
  EXPECT_TRUE(flag.IsDefaultForIndex(1));
}

TEST_F(UseCvdallocFlagTest, PerInstanceUnsetAndExplicit) {
  const Defaults defaults = DefaultsWithCvdalloc(true);
  gflags::SetCommandLineOption("use_cvdalloc", "unset,true");
  const UseCvdallocFlag flag = CF_ASSERT(UseCvdallocFlag::FromGlobalGflags(
      defaults, MakeGuestConfigs({DeviceType::Auto, DeviceType::Auto})));

  EXPECT_FALSE(flag.ForIndex(0));
  EXPECT_TRUE(flag.ForIndex(1));
  EXPECT_FALSE(flag.IsDefault());
  EXPECT_TRUE(flag.IsDefaultForIndex(0));
  EXPECT_FALSE(flag.IsDefaultForIndex(1));
}

}  // namespace
}  // namespace cuttlefish
