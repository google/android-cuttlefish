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

#include "cuttlefish/host/libs/config/ti50_emulator.h"

#include <utility>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/io/in_memory_fs.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

TEST(Ti50EmulatorConfigTest, DetectsLegacyVsStandaloneBundles) {
  InMemoryFilesystem fs;
  ASSERT_THAT(fs.CreateFile("/bundle/run.sh"), IsOk());
  ASSERT_THAT(fs.CreateFile("/bundle/ti50-emulator-kernel"), IsOk());

  EXPECT_TRUE(IsLegacyTi50Emulator("/bundle/run.sh", fs));
  EXPECT_TRUE(IsLegacyTi50Emulator("/bundle//run.sh", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/bundle/", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/bundle/.", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/bundle/..", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/missing/run.sh", fs));

  // Standalone ti50a-emulator takes precedence over ti50-emulator-kernel.
  ASSERT_THAT(fs.CreateFile("/bundle/ti50a-emulator"), IsOk());
  EXPECT_FALSE(IsLegacyTi50Emulator("/bundle/ti50a-emulator", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/bundle/run.sh", fs));
}

TEST(Ti50EmulatorConfigTest, RelativeAndRootPaths) {
  InMemoryFilesystem fs;
  ASSERT_THAT(fs.CreateFile("ti50-emulator-kernel"), IsOk());
  EXPECT_TRUE(IsLegacyTi50Emulator("run.sh", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator(".", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("..", fs));

  ASSERT_THAT(fs.CreateFile("/ti50-emulator-kernel"), IsOk());
  EXPECT_TRUE(IsLegacyTi50Emulator("/run.sh", fs));
  EXPECT_TRUE(IsLegacyTi50Emulator("//run.sh", fs));
  EXPECT_FALSE(IsLegacyTi50Emulator("/", fs));
}

TEST(Ti50EmulatorConfigTest, PerInstanceTi50PathUsesTi50Subdirectory) {
  CuttlefishConfig config;
  config.set_root_dir("/tmp/cf_root");
  const CuttlefishConfig::InstanceSpecific instance =
      std::as_const(config).ForInstance(1);

  EXPECT_EQ(PerInstanceTi50Path(instance), "/tmp/cf_root/instances/cvd-1/ti50");
  EXPECT_EQ(PerInstanceTi50Path(instance, "direct_tpm_fifo"),
            "/tmp/cf_root/instances/cvd-1/ti50/direct_tpm_fifo");
}

}  // namespace
}  // namespace cuttlefish
