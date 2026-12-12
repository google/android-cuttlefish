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
#include "fruit/component.h"
#include "fruit/injector.h"
#include "gflags/gflags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/display.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/touchpad.h"
#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/feature.h"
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

fruit::Component<> TestFlagsComponent(SystemImageDirFlag* system_image_dir) {
  return fruit::createComponent()
      .bindInstance(*system_image_dir)
      .install(ConfigFlagComponent)
      .install(DisplaysConfigsComponent)
      .install(DisplaysConfigsFlagComponent)
      .install(TouchpadsConfigsComponent)
      .install(TouchpadsConfigsFlagComponent);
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

  void RunConfigFlags(const std::vector<std::string>& android_infos,
                      std::vector<std::string> args = {}) {
    std::vector<std::string> dirs;
    dirs.reserve(android_infos.size());
    for (size_t i = 0; i < android_infos.size(); ++i) {
      fs::path dir = root_ / ("img" + std::to_string(i));
      WriteFile(dir / "android-info.txt", android_infos[i]);
      dirs.push_back(dir.string());
    }
    const std::string joined = absl::StrJoin(dirs, ",");
    ASSERT_FALSE(
        gflags::SetCommandLineOption("system_image_dir", joined.c_str())
            .empty());
    Result<SystemImageDirFlag> sys_dirs =
        SystemImageDirFlag::FromGlobalGflags();
    ASSERT_THAT(sys_dirs, IsOk());
    sys_dirs_ = std::make_unique<SystemImageDirFlag>(std::move(*sys_dirs));
    injector_ = std::make_unique<fruit::Injector<>>(TestFlagsComponent,
                                                    sys_dirs_.get());
    ASSERT_THAT(FlagFeature::ProcessFlags(
                    injector_->getMultibindings<FlagFeature>(), args),
                IsOk());
  }

  gflags::FlagSaver flag_saver_;
  fs::path root_;
  fs::path host_out_;
  std::unique_ptr<ScopedEnvVar> env_;
  std::unique_ptr<SystemImageDirFlag> sys_dirs_;
  std::unique_ptr<fruit::Injector<>> injector_;
};

TEST_F(ConfigFlagPrecedenceTest, AsymmetricMultiInstancePresetsPadWithUnset) {
  RunConfigFlags({"config=phone\n", "config=auto\n", "config=glasses\n"});

  EXPECT_EQ(FLAGS_x_res, "720,0,450");
  EXPECT_EQ(FLAGS_y_res, "1348,0,450");
  EXPECT_EQ(FLAGS_dpi, "280,0,160");
  EXPECT_EQ(FLAGS_use_sdcard, "true,true,false");
  EXPECT_EQ(FLAGS_enable_vhal_proxy_server, "false,true,false");

  Result<MemoryMbFlag> mem = MemoryMbFlag::FromGlobalGflags();
  ASSERT_THAT(mem, IsOk());
  EXPECT_EQ(mem->ForIndex(0), 4096);
  EXPECT_EQ(mem->ForIndex(1), 8192);
  EXPECT_EQ(mem->ForIndex(2), 1536);
}

TEST_F(ConfigFlagPrecedenceTest, PerInstancePresetsDoNotLeakAcrossInstances) {
  RunConfigFlags({"config=phone\n", "config=auto\n", "config=glasses\n"},
                 {"--touchpad=width=800,height=400,type=touch_navigation"});

  const DisplaysConfigs& displays =
      *injector_->getMultibindings<DisplaysConfigs>()[0];
  const TouchpadsConfigs& touchpads =
      *injector_->getMultibindings<TouchpadsConfigs>()[0];

  EXPECT_THAT(displays.GetConfigs(), IsEmpty());
  EXPECT_THAT(displays.GetPresetConfigs(0), IsEmpty());
  ASSERT_THAT(displays.GetPresetConfigs(1), SizeIs(2));
  EXPECT_EQ(displays.GetPresetConfigs(1)[0].width, 1920);
  EXPECT_EQ(displays.GetPresetConfigs(1)[1].width, 400);
  EXPECT_THAT(displays.GetPresetConfigs(2), IsEmpty());

  ASSERT_THAT(touchpads.GetConfigs(), SizeIs(1));
  EXPECT_EQ(touchpads.GetConfigs()[0].width, 800);
  EXPECT_THAT(touchpads.GetPresetConfigs(0), IsEmpty());
  EXPECT_THAT(touchpads.GetPresetConfigs(1), IsEmpty());
  ASSERT_THAT(touchpads.GetPresetConfigs(2), SizeIs(1));
  EXPECT_EQ(touchpads.GetPresetConfigs(2)[0].width, 420);
}

TEST_F(ConfigFlagPrecedenceTest,
       SingleExplicitConfigBroadcastsPresetToAllInstances) {
  RunConfigFlags({"config=phone\n", "config=phone\n"}, {"--config=glasses"});

  const TouchpadsConfigs& touchpads =
      *injector_->getMultibindings<TouchpadsConfigs>()[0];
  const ConfigFlag& config_flag = *injector_->getMultibindings<ConfigFlag>()[0];
  EXPECT_FALSE(config_flag.IsDefault());
  EXPECT_TRUE(config_flag.HasExplicitPresetFlag(0, "memory_mb"));
  EXPECT_TRUE(config_flag.HasExplicitPresetFlag(1, "touchpad"));
  ASSERT_THAT(touchpads.GetPresetConfigs(0), SizeIs(1));
  ASSERT_THAT(touchpads.GetPresetConfigs(1), SizeIs(1));
  EXPECT_EQ(touchpads.GetPresetConfigs(1)[0].width, 420);
}

TEST_F(ConfigFlagPrecedenceTest, ExplicitPresetFlagTrackingPerInstance) {
  RunConfigFlags({"config=phone\n", "config=glasses\n"});
  const ConfigFlag& implicit_cfg =
      *injector_->getMultibindings<ConfigFlag>()[0];
  EXPECT_TRUE(implicit_cfg.IsDefault());
  EXPECT_FALSE(implicit_cfg.HasExplicitPresetFlag(0, "memory_mb"));
  EXPECT_FALSE(implicit_cfg.HasExplicitPresetFlag(1, "touchpad"));

  RunConfigFlags({"config=phone\n", "config=phone\n"},
                 {"--config=auto,glasses"});
  const ConfigFlag& explicit_cfg =
      *injector_->getMultibindings<ConfigFlag>()[0];
  EXPECT_FALSE(explicit_cfg.IsDefault());
  EXPECT_TRUE(
      explicit_cfg.HasExplicitPresetFlag(0, "enable_vhal_proxy_server"));
  EXPECT_FALSE(explicit_cfg.HasExplicitPresetFlag(0, "touchpad"));
  EXPECT_TRUE(explicit_cfg.HasExplicitPresetFlag(1, "touchpad"));
  EXPECT_TRUE(explicit_cfg.HasExplicitPresetFlag(1, "x_res"));
  EXPECT_FALSE(
      explicit_cfg.HasExplicitPresetFlag(1, "enable_vhal_proxy_server"));
}

TEST(ConfigPrecedenceTest, TouchpadPrecedenceAcrossAllTiers) {
  using Type = CuttlefishConfig::TouchpadConfig::Type;
  const std::vector<CuttlefishConfig::TouchpadConfig> cli = {
      {.width = 800, .height = 400, .type = Type::kTouchNavigation}};
  const std::vector<CuttlefishConfig::TouchpadConfig> preset = {
      {.width = 420, .height = 70, .type = Type::kTouchpad}};
  const std::vector<CuttlefishConfig::TouchpadConfig> guest = {
      {.width = 420, .height = 70, .type = Type::kTouchNavigation}};

  // Explicit CLI > explicit --config > guest_config > implicit preset.
  EXPECT_EQ(ResolveTouchpadConfigs(cli, preset, guest, true)[0].width, 800);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, guest, true)[0].type,
            Type::kTouchpad);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, guest, false)[0].type,
            Type::kTouchNavigation);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, {}, false)[0].type,
            Type::kTouchpad);
  EXPECT_THAT(ResolveTouchpadConfigs({}, {}, {}, false), IsEmpty());
}

TEST(ConfigPrecedenceTest, DisplayPrecedenceAcrossAllTiers) {
  const CuttlefishConfig::DisplayConfig proto = {
      .width = 1080, .height = 2400, .dpi = 428, .refresh_rate_hz = 60};
  const CuttlefishConfig::DisplayConfig cli = {
      .width = 800, .height = 600, .dpi = 200, .refresh_rate_hz = 60};
  const CuttlefishConfig::DisplayConfig preset = {
      .width = 1920, .height = 1080, .dpi = 140, .refresh_rate_hz = 60};
  const CuttlefishConfig::DisplayConfig guest = {
      .width = 450, .height = 450, .dpi = 160, .refresh_rate_hz = 60};
  const CuttlefishConfig::DisplayConfig xy = {
      .width = 720, .height = 1348, .dpi = 280, .refresh_rate_hz = 60};

  // 1. Non-empty proto beats everything.
  EXPECT_EQ(ResolveDisplayConfigs({.proto_displays = {{proto}},
                                   .cli_displays = {cli},
                                   .preset_displays = {preset},
                                   .guest_displays = {guest},
                                   .explicit_config_preset = true,
                                   .explicit_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            1080);

  // 2. Empty proto falls through to CLI --display.
  EXPECT_EQ(
      ResolveDisplayConfigs(
          {.proto_displays = std::vector<CuttlefishConfig::DisplayConfig>{},
           .cli_displays = {cli},
           .preset_displays = {preset},
           .guest_displays = {guest},
           .explicit_config_preset = true,
           .fallback_xy_res = xy})[0]
          .width,
      800);

  // 3. Explicit --x_res/--y_res beats explicit --config and guest_config
  //    (and yields headless when fallback_xy_res is nullopt).
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = {preset},
                                   .guest_displays = {guest},
                                   .explicit_config_preset = true,
                                   .explicit_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            720);
  EXPECT_THAT(ResolveDisplayConfigs({.preset_displays = {preset},
                                     .guest_displays = {guest},
                                     .explicit_config_preset = true,
                                     .explicit_xy_res = true}),
              IsEmpty());

  // 4. Explicit --config (display* or x_res/y_res) beats guest_config.
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = {preset},
                                   .guest_displays = {guest},
                                   .explicit_config_preset = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            1920);
  EXPECT_EQ(ResolveDisplayConfigs({.guest_displays = {guest},
                                   .explicit_config_preset = true,
                                   .explicit_config_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            720);

  // 5. guest_config beats implicit preset (display* and x_res/y_res).
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = {preset},
                                   .guest_displays = {guest},
                                   .fallback_xy_res = xy})[0]
                .width,
            450);

  // 6-7. Implicit preset display* beats fallback x_res/y_res; otherwise x_res.
  EXPECT_EQ(ResolveDisplayConfigs(
                {.preset_displays = {preset}, .fallback_xy_res = xy})[0]
                .width,
            1920);
  EXPECT_EQ(ResolveDisplayConfigs({.fallback_xy_res = xy})[0].width, 720);
}

}  // namespace
}  // namespace cuttlefish
