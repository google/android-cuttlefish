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

#include <stddef.h>
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_join.h"
#include "gflags/gflags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/touchpad.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_sdcard.h"
#include "cuttlefish/host/libs/config/apply_config_flags.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/display.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

namespace fs = std::filesystem;

class ScopedEnvVar {
 public:
  ScopedEnvVar(const char* name, const std::string& value) : name_(name) {
    if (const char* prev = getenv(name_)) {
      prev_ = prev;
    }
    setenv(name_, value.c_str(), 1);
  }
  ~ScopedEnvVar() {
    if (prev_.has_value()) {
      setenv(name_, prev_->c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

 private:
  const char* name_;
  std::optional<std::string> prev_;
};

void WriteFile(const fs::path& path, const std::string& contents) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path);
  out << contents;
  ASSERT_TRUE(out.good());
}

class ConfigFlagPrecedenceTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    root_ = fs::path(testing::TempDir()) /
            (std::string("cfg_prec_") + info->name());
    fs::remove_all(root_);
    host_out_ = root_ / "host";
    env_ =
        std::make_unique<ScopedEnvVar>("ANDROID_HOST_OUT", host_out_.string());

    WriteFile(host_out_ / "etc/cvd_config/cvd_config_phone.json", R"({
      "x_res": 720,
      "y_res": 1348,
      "dpi": 280,
      "memory_mb": 4096
    })");
    WriteFile(host_out_ / "etc/cvd_config/cvd_config_glasses.json", R"({
      "x_res": 450,
      "y_res": 450,
      "dpi": 160,
      "memory_mb": 1536,
      "use_sdcard": false,
      "touchpad": "width=420,height=70"
    })");
    WriteFile(host_out_ / "etc/cvd_config/cvd_config_auto.json", R"({
      "display0": "width=1920,height=1080,dpi=140",
      "display1": "width=400,height=600,dpi=120",
      "memory_mb": 8192,
      "enable_vhal_proxy_server": true
    })");
  }

  void TearDown() override {
    env_.reset();
    fs::remove_all(root_);
  }

  Result<ArgsWithAppliedConfig> RunApplyConfigFlags(
      const std::vector<std::string>& android_infos,
      std::vector<std::string> args = {}) {
    std::vector<std::string> dirs;
    dirs.reserve(android_infos.size());
    for (size_t i = 0; i < android_infos.size(); ++i) {
      fs::path dir = root_ / ("img" + std::to_string(i));
      WriteFile(dir / "android-info.txt", android_infos[i]);
      dirs.push_back(dir.string());
    }
    const std::string joined = absl::StrJoin(dirs, ",");
    CF_EXPECT(!gflags::SetCommandLineOption("system_image_dir", joined.c_str())
                   .empty());
    SystemImageDirFlag sys_dirs =
        CF_EXPECT(SystemImageDirFlag::FromGlobalGflags());
    return ApplyConfigFlags(sys_dirs, std::move(args));
  }

  gflags::FlagSaver flag_saver_;
  fs::path root_;
  fs::path host_out_;
  std::unique_ptr<ScopedEnvVar> env_;
};

TEST_F(ConfigFlagPrecedenceTest, AsymmetricMultiInstancePresetsPadWithUnset) {
  ASSERT_THAT(RunApplyConfigFlags(
                  {"config=phone\n", "config=auto\n", "config=glasses\n"}),
              IsOk());

  EXPECT_EQ(FLAGS_x_res, "720,0,450");
  EXPECT_EQ(FLAGS_y_res, "1348,0,450");
  EXPECT_EQ(FLAGS_dpi, "280,0,160");
  EXPECT_EQ(FLAGS_enable_vhal_proxy_server, "false,true,false");

  Result<UseSdcardFlag> sdcard = UseSdcardFlag::FromGlobalGflags();
  ASSERT_THAT(sdcard, IsOk());
  EXPECT_TRUE(sdcard->ForIndex(0));
  EXPECT_TRUE(sdcard->ForIndex(1));
  EXPECT_FALSE(sdcard->ForIndex(2));

  Result<MemoryMbFlag> mem = MemoryMbFlag::FromGlobalGflags({});
  ASSERT_THAT(mem, IsOk());
  EXPECT_EQ(mem->ForIndex(0), 4096);
  EXPECT_EQ(mem->ForIndex(1), 8192);
  EXPECT_EQ(mem->ForIndex(2), 1536);
}

TEST_F(ConfigFlagPrecedenceTest, AutoThenPhoneResolvesLeadingUnsetDefault) {
  // Regression test for b/554046764: instance 0 omitting x_res must resolve
  // to the gflags default (0) rather than poisoning defaults with "unset".
  ASSERT_THAT(RunApplyConfigFlags({"config=auto\n", "config=phone\n"}), IsOk());

  EXPECT_EQ(FLAGS_x_res, "0,720");
  EXPECT_EQ(FLAGS_y_res, "0,1348");
  EXPECT_EQ(FLAGS_dpi, "0,280");
  EXPECT_EQ(FLAGS_enable_vhal_proxy_server, "true,false");

  Result<FromGflags<int>> x_res = IntFromGlobalGflags(
      gflags::GetCommandLineFlagInfoOrDie("x_res"), "x_res");
  ASSERT_THAT(x_res, IsOk());
  EXPECT_THAT(x_res->values, ::testing::ElementsAre(0, 720));
}

TEST_F(ConfigFlagPrecedenceTest,
       GlassesThenPhoneWithPartialCliUnsetPreservesPhoneDefault) {
  ASSERT_FALSE(
      gflags::SetCommandLineOption("use_sdcard", "true,unset").empty());
  ASSERT_THAT(RunApplyConfigFlags({"config=glasses\n", "config=phone\n"}),
              IsOk());

  Result<UseSdcardFlag> sdcard = UseSdcardFlag::FromGlobalGflags();
  ASSERT_THAT(sdcard, IsOk());
  EXPECT_TRUE(sdcard->ForIndex(0));
  EXPECT_FALSE(sdcard->IsDefaultForIndex(0));
  EXPECT_TRUE(sdcard->ForIndex(1));
  EXPECT_TRUE(sdcard->IsDefaultForIndex(1));
}

TEST_F(ConfigFlagPrecedenceTest, PerInstancePresetsDoNotLeakAcrossInstances) {
  Result<ArgsWithAppliedConfig> applied = RunApplyConfigFlags(
      {"config=phone\n", "config=auto\n", "config=glasses\n"},
      {"--touchpad=width=800,height=400,type=touch_navigation"});
  ASSERT_THAT(applied, IsOk());

  Result<std::vector<CuttlefishConfig::DisplayConfig>> cli_displays =
      ParseDisplayConfigsFromArgs(applied->Args());
  ASSERT_THAT(cli_displays, IsOk());
  EXPECT_THAT(*cli_displays, IsEmpty());

  Result<std::vector<CuttlefishConfig::TouchpadConfig>> cli_touchpads =
      ParseTouchpadConfigsFromArgs(applied->Args());
  ASSERT_THAT(cli_touchpads, IsOk());
  ASSERT_THAT(*cli_touchpads, SizeIs(1));
  EXPECT_EQ((*cli_touchpads)[0].width, 800);

  ASSERT_THAT(applied->PerInstancePresetArgs(), SizeIs(3));
  std::vector<std::vector<CuttlefishConfig::DisplayConfig>> preset_displays;
  std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> preset_touchpads;
  for (const std::vector<std::string>& instance_args :
       applied->PerInstancePresetArgs()) {
    std::vector<std::string> copy = instance_args;
    Result<std::vector<CuttlefishConfig::DisplayConfig>> d =
        ParseDisplayConfigsFromArgs(copy);
    ASSERT_THAT(d, IsOk());
    preset_displays.push_back(std::move(*d));
    Result<std::vector<CuttlefishConfig::TouchpadConfig>> t =
        ParseTouchpadConfigsFromArgs(copy);
    ASSERT_THAT(t, IsOk());
    preset_touchpads.push_back(std::move(*t));
    EXPECT_THAT(copy, IsEmpty());
  }

  EXPECT_THAT(preset_displays[0], IsEmpty());
  ASSERT_THAT(preset_displays[1], SizeIs(2));
  EXPECT_EQ(preset_displays[1][0].width, 1920);
  EXPECT_EQ(preset_displays[1][1].width, 400);
  EXPECT_THAT(preset_displays[2], IsEmpty());

  EXPECT_THAT(preset_touchpads[0], IsEmpty());
  EXPECT_THAT(preset_touchpads[1], IsEmpty());
  ASSERT_THAT(preset_touchpads[2], SizeIs(1));
  EXPECT_EQ(preset_touchpads[2][0].width, 420);
}

TEST_F(ConfigFlagPrecedenceTest, SingleExplicitConfigHasSinglePresetEntry) {
  Result<ArgsWithAppliedConfig> applied = RunApplyConfigFlags(
      {"config=phone\n", "config=phone\n"}, {"--config=glasses"});
  ASSERT_THAT(applied, IsOk());

  ASSERT_THAT(applied->PerInstancePresetArgs(), SizeIs(1));
  std::vector<std::string> copy = applied->PerInstancePresetArgs()[0];
  Result<std::vector<CuttlefishConfig::TouchpadConfig>> touchpads =
      ParseTouchpadConfigsFromArgs(copy);
  ASSERT_THAT(touchpads, IsOk());
  ASSERT_THAT(*touchpads, SizeIs(1));
  EXPECT_EQ((*touchpads)[0].width, 420);
}

}  // namespace
}  // namespace cuttlefish
