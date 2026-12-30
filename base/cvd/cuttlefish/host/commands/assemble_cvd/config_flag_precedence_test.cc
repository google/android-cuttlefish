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

#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/display.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/blank_data_image_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/enable_vhal_proxy_server.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/touchpad.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_sdcard.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/x_res.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/y_res.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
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
  Result<ArgsWithAppliedConfig> applied = RunApplyConfigFlags(
      {"config=phone\n", "config=auto\n", "config=glasses\n"});
  ASSERT_THAT(applied, IsOk());

  Result<XResFlag> x_res = XResFlag::FromGlobalGflags();
  ASSERT_THAT(x_res, IsOk());
  EXPECT_THAT(x_res->AsVector(), ::testing::ElementsAre(720, 0, 450));
  Result<YResFlag> y_res = YResFlag::FromGlobalGflags();
  ASSERT_THAT(y_res, IsOk());
  EXPECT_THAT(y_res->AsVector(), ::testing::ElementsAre(1348, 0, 450));
  EXPECT_EQ(FLAGS_dpi, "280,0,160");

  Result<EnableVhalProxyServerFlag> vhal =
      EnableVhalProxyServerFlag::FromGlobalGflags({}, *applied);
  ASSERT_THAT(vhal, IsOk());
  EXPECT_THAT(vhal->AsVector(), ::testing::ElementsAre(false, true, false));

  Result<UseSdcardFlag> sdcard = UseSdcardFlag::FromGlobalGflags({}, *applied);
  ASSERT_THAT(sdcard, IsOk());
  EXPECT_TRUE(sdcard->ForIndex(0));
  EXPECT_TRUE(sdcard->ForIndex(1));
  EXPECT_FALSE(sdcard->ForIndex(2));

  GuestConfig default_guest;
  default_guest.target_arch = Arch::X86_64;
  Result<VmManagerFlag> vmm = VmManagerFlag::FromGlobalGflags({default_guest});
  ASSERT_THAT(vmm, IsOk());
  Result<MemoryMbFlag> mem = MemoryMbFlag::FromGlobalGflags({}, *applied, *vmm);
  ASSERT_THAT(mem, IsOk());
  EXPECT_EQ(mem->ForIndex(0), 4096);
  EXPECT_EQ(mem->ForIndex(1), 8192);
  EXPECT_EQ(mem->ForIndex(2), 1536);
}

TEST_F(ConfigFlagPrecedenceTest, AutoThenPhoneResolvesLeadingUnsetDefault) {
  // Regression test for b/554046764: instance 0 omitting x_res must resolve
  // to the gflags default (0) rather than poisoning defaults with "unset".
  Result<ArgsWithAppliedConfig> applied =
      RunApplyConfigFlags({"config=auto\n", "config=phone\n"});
  ASSERT_THAT(applied, IsOk());

  EXPECT_EQ(FLAGS_dpi, "0,280");
  Result<XResFlag> x_res = XResFlag::FromGlobalGflags();
  ASSERT_THAT(x_res, IsOk());
  EXPECT_THAT(x_res->AsVector(), ::testing::ElementsAre(0, 720));
  Result<YResFlag> y_res = YResFlag::FromGlobalGflags();
  ASSERT_THAT(y_res, IsOk());
  EXPECT_THAT(y_res->AsVector(), ::testing::ElementsAre(0, 1348));
  Result<EnableVhalProxyServerFlag> vhal =
      EnableVhalProxyServerFlag::FromGlobalGflags({}, *applied);
  ASSERT_THAT(vhal, IsOk());
  EXPECT_THAT(vhal->AsVector(), ::testing::ElementsAre(true, false));
}

TEST_F(ConfigFlagPrecedenceTest,
       GlassesThenPhoneWithPartialCliUnsetPreservesPhoneDefault) {
  ASSERT_FALSE(
      gflags::SetCommandLineOption("use_sdcard", "true,unset").empty());
  Result<ArgsWithAppliedConfig> applied =
      RunApplyConfigFlags({"config=glasses\n", "config=phone\n"});
  ASSERT_THAT(applied, IsOk());

  Result<UseSdcardFlag> sdcard = UseSdcardFlag::FromGlobalGflags({}, *applied);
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

  const std::vector<std::vector<std::string>> preset_args =
      applied->PerInstancePresetArgs();
  ASSERT_THAT(preset_args, SizeIs(3));
  std::vector<std::vector<CuttlefishConfig::DisplayConfig>> preset_displays;
  std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> preset_touchpads;
  for (const std::vector<std::string>& instance_args : preset_args) {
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

  EXPECT_TRUE(applied->HasExplicitConfigFlag());
  EXPECT_TRUE(applied->HasExplicitPresetFlag(0, "memory_mb"));
  EXPECT_TRUE(applied->HasExplicitPresetFlag(1, "touchpad"));
  EXPECT_FALSE(applied->HasExplicitPresetFlag(1, "enable_vhal_proxy_server"));

  const std::vector<std::vector<std::string>> preset_args =
      applied->PerInstancePresetArgs();
  ASSERT_THAT(preset_args, SizeIs(1));
  std::vector<std::string> copy = preset_args[0];
  Result<std::vector<CuttlefishConfig::TouchpadConfig>> touchpads =
      ParseTouchpadConfigsFromArgs(copy);
  ASSERT_THAT(touchpads, IsOk());
  ASSERT_THAT(*touchpads, SizeIs(1));
  EXPECT_EQ((*touchpads)[0].width, 420);
}

TEST_F(ConfigFlagPrecedenceTest, ExplicitPresetFlagTrackingPerInstance) {
  {
    gflags::FlagSaver scoped_saver;
    auto implicit_cfg =
        RunApplyConfigFlags({"config=phone\n", "config=glasses\n"});
    ASSERT_THAT(implicit_cfg, IsOk());
    EXPECT_FALSE(implicit_cfg->HasExplicitConfigFlag());
    EXPECT_FALSE(implicit_cfg->HasExplicitPresetFlag(0, "memory_mb"));
    EXPECT_FALSE(implicit_cfg->HasExplicitPresetFlag(1, "touchpad"));
  }
  {
    gflags::FlagSaver scoped_saver;
    auto explicit_cfg = RunApplyConfigFlags(
        {"config=phone\n", "config=phone\n"}, {"--config=auto,glasses"});
    ASSERT_THAT(explicit_cfg, IsOk());
    EXPECT_TRUE(explicit_cfg->HasExplicitConfigFlag());
    EXPECT_TRUE(
        explicit_cfg->HasExplicitPresetFlag(0, "enable_vhal_proxy_server"));
    EXPECT_FALSE(explicit_cfg->HasExplicitPresetFlag(0, "use_sdcard"));
    EXPECT_TRUE(explicit_cfg->HasExplicitPresetFlag(1, "x_res"));
    EXPECT_TRUE(explicit_cfg->HasExplicitPresetFlag(1, "use_sdcard"));
    EXPECT_FALSE(
        explicit_cfg->HasExplicitPresetFlag(1, "enable_vhal_proxy_server"));
  }
}

TEST_F(ConfigFlagPrecedenceTest, PerInstanceUnsetPreservesSiblingDefaults) {
  ASSERT_FALSE(gflags::SetCommandLineOption("x_res", "800,unset").empty());
  ASSERT_FALSE(gflags::SetCommandLineOption("y_res", "600,unset").empty());
  ASSERT_FALSE(
      gflags::SetCommandLineOption("enable_vhal_proxy_server", "true,unset")
          .empty());
  Result<ArgsWithAppliedConfig> applied =
      RunApplyConfigFlags({"config=phone\n", "config=auto\n"});
  ASSERT_THAT(applied, IsOk());

  auto x_res = XResFlag::FromGlobalGflags();
  auto y_res = YResFlag::FromGlobalGflags();
  auto vhal = EnableVhalProxyServerFlag::FromGlobalGflags({}, *applied);
  ASSERT_THAT(x_res, IsOk());
  ASSERT_THAT(y_res, IsOk());
  ASSERT_THAT(vhal, IsOk());
  EXPECT_THAT(x_res->AsVector(), ::testing::ElementsAre(800, 0));
  EXPECT_FALSE(x_res->IsDefaultForIndex(0));
  EXPECT_TRUE(x_res->IsDefaultForIndex(1));
  EXPECT_THAT(y_res->AsVector(), ::testing::ElementsAre(600, 0));
  EXPECT_FALSE(y_res->IsDefaultForIndex(0));
  EXPECT_TRUE(y_res->IsDefaultForIndex(1));
  EXPECT_THAT(vhal->AsVector(), ::testing::ElementsAre(true, true));
  EXPECT_FALSE(vhal->IsDefaultForIndex(0));
  EXPECT_TRUE(vhal->IsDefaultForIndex(1));
}

TEST_F(ConfigFlagPrecedenceTest, GuestConfigFlagPrecedence) {
  std::vector<GuestConfig> guests(2);
  guests[0].target_arch = Arch::X86_64;
  guests[1].target_arch = Arch::X86_64;
  guests[0].memory_mb = 3072;
  guests[1].memory_mb = 3072;
  guests[0].use_sdcard = true;
  guests[1].use_sdcard = true;
  guests[0].vhal_proxy_server_enabled = false;
  guests[1].vhal_proxy_server_enabled = false;

  // Implicit presets: guest_config wins over implicit auto/glasses presets.
  {
    gflags::FlagSaver scoped_saver;
    auto applied = RunApplyConfigFlags({"config=auto\n", "config=glasses\n"});
    ASSERT_THAT(applied, IsOk());
    Result<VmManagerFlag> vmm = VmManagerFlag::FromGlobalGflags(guests);
    ASSERT_THAT(vmm, IsOk());
    auto mem = MemoryMbFlag::FromGlobalGflags(guests, *applied, *vmm);
    auto sdcard = UseSdcardFlag::FromGlobalGflags(guests, *applied);
    auto vhal = EnableVhalProxyServerFlag::FromGlobalGflags(guests, *applied);
    ASSERT_THAT(mem, IsOk());
    ASSERT_THAT(sdcard, IsOk());
    ASSERT_THAT(vhal, IsOk());
    EXPECT_THAT(mem->AsVector(), ::testing::ElementsAre(3072, 3072));
    EXPECT_THAT(sdcard->AsVector(), ::testing::ElementsAre(true, true));
    EXPECT_THAT(vhal->AsVector(), ::testing::ElementsAre(false, false));
  }

  // Explicit --config=auto,glasses: explicit preset flags win over guest_config
  // per instance, while fields omitted by a preset still fall back to guest.
  {
    gflags::FlagSaver scoped_saver;
    auto applied = RunApplyConfigFlags({"config=phone\n", "config=phone\n"},
                                       {"--config=auto,glasses"});
    ASSERT_THAT(applied, IsOk());
    Result<VmManagerFlag> vmm = VmManagerFlag::FromGlobalGflags(guests);
    ASSERT_THAT(vmm, IsOk());
    auto mem = MemoryMbFlag::FromGlobalGflags(guests, *applied, *vmm);
    auto sdcard = UseSdcardFlag::FromGlobalGflags(guests, *applied);
    auto vhal = EnableVhalProxyServerFlag::FromGlobalGflags(guests, *applied);
    ASSERT_THAT(mem, IsOk());
    ASSERT_THAT(sdcard, IsOk());
    ASSERT_THAT(vhal, IsOk());
    EXPECT_THAT(mem->AsVector(), ::testing::ElementsAre(8192, 1536));
    EXPECT_THAT(sdcard->AsVector(), ::testing::ElementsAre(true, false));
    EXPECT_THAT(vhal->AsVector(), ::testing::ElementsAre(true, false));
  }
}

TEST(ConfigPrecedenceTest, TouchpadPrecedenceAcrossAllTiers) {
  using Type = CuttlefishConfig::TouchpadConfig::Type;
  const std::vector<CuttlefishConfig::TouchpadConfig> cli = {
      {.width = 800, .height = 400, .type = Type::kTouchNavigation}};
  const std::vector<CuttlefishConfig::TouchpadConfig> preset = {
      {.width = 420, .height = 70, .type = Type::kTouchpad}};
  const std::vector<CuttlefishConfig::TouchpadConfig> guest = {
      {.width = 420, .height = 70, .type = Type::kTouchNavigation}};

  EXPECT_EQ(ResolveTouchpadConfigs(cli, preset, guest, true)[0].width, 800);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, guest, true)[0].type,
            Type::kTouchpad);
  EXPECT_EQ(ResolveTouchpadConfigs({}, {}, guest, true)[0].type,
            Type::kTouchNavigation);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, guest, false)[0].type,
            Type::kTouchNavigation);
  EXPECT_EQ(ResolveTouchpadConfigs({}, preset, {}, false)[0].type,
            Type::kTouchpad);
  EXPECT_THAT(ResolveTouchpadConfigs({}, {}, {}, false), IsEmpty());
}

TEST(ConfigPrecedenceTest, DisplayPrecedenceAcrossAllTiers) {
  auto disp = [](int w, int h, int dpi) {
    return CuttlefishConfig::DisplayConfig{
        .width = w, .height = h, .dpi = dpi, .refresh_rate_hz = 60};
  };
  const std::vector<CuttlefishConfig::DisplayConfig> proto = {
      disp(1080, 2400, 428)};
  const std::vector<CuttlefishConfig::DisplayConfig> cli = {
      disp(800, 600, 200)};
  const std::vector<CuttlefishConfig::DisplayConfig> preset = {
      disp(1920, 1080, 140)};
  const std::vector<CuttlefishConfig::DisplayConfig> guest = {
      disp(450, 450, 160)};
  const auto xy = disp(720, 1348, 280);

  // proto > cli --display > explicit --x_res/--y_res > explicit --config >
  // guest_config > implicit preset > fallback x_res/y_res.
  EXPECT_EQ(ResolveDisplayConfigs({.proto_displays = proto,
                                   .cli_displays = cli,
                                   .preset_displays = preset,
                                   .guest_displays = guest,
                                   .explicit_config_preset = true,
                                   .explicit_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            1080);
  EXPECT_EQ(ResolveDisplayConfigs({.cli_displays = cli,
                                   .preset_displays = preset,
                                   .guest_displays = guest,
                                   .explicit_config_preset = true,
                                   .explicit_xy_res = true})[0]
                .width,
            800);
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = preset,
                                   .guest_displays = guest,
                                   .explicit_config_preset = true,
                                   .explicit_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            720);
  EXPECT_THAT(ResolveDisplayConfigs({.preset_displays = preset,
                                     .guest_displays = guest,
                                     .explicit_config_preset = true,
                                     .explicit_xy_res = true}),
              IsEmpty());
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = preset,
                                   .guest_displays = guest,
                                   .explicit_config_preset = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            1920);
  EXPECT_EQ(ResolveDisplayConfigs({.guest_displays = guest,
                                   .explicit_config_preset = true,
                                   .explicit_config_xy_res = true,
                                   .fallback_xy_res = xy})[0]
                .width,
            720);
  EXPECT_EQ(ResolveDisplayConfigs({.preset_displays = preset,
                                   .guest_displays = guest,
                                   .fallback_xy_res = xy})[0]
                .width,
            450);
  EXPECT_EQ(ResolveDisplayConfigs(
                {.preset_displays = preset, .fallback_xy_res = xy})[0]
                .width,
            1920);
  EXPECT_EQ(ResolveDisplayConfigs({.fallback_xy_res = xy})[0].width, 720);
  EXPECT_THAT(ResolveDisplayConfigs({}), IsEmpty());
}

TEST_F(ConfigFlagPrecedenceTest, BlankDataImageMbPrecedence) {
  WriteFile(host_out_ / "etc/cvd_config/cvd_config_large_data.json",
            R"({"blank_data_image_mb": 16384})");
  auto resolve =
      [&](std::vector<std::string> infos, std::vector<std::string> args,
          const char* cli_val = nullptr) -> Result<std::vector<int>> {
    gflags::FlagSaver scoped_saver;
    if (cli_val != nullptr) {
      CF_EXPECT(!gflags::SetCommandLineOption("blank_data_image_mb", cli_val)
                     .empty());
    }
    std::vector<GuestConfig> guests(infos.size());
    for (auto& g : guests) {
      g.blank_data_image_mb = 4096;
    }
    auto applied = CF_EXPECT(RunApplyConfigFlags(infos, std::move(args)));
    auto flag =
        CF_EXPECT(BlankDataImageMbFlag::FromGlobalGflags(guests, applied));
    return flag.AsVector();
  };

  EXPECT_THAT(resolve({"config=large_data\n", "config=phone\n"}, {}),
              IsOkAndValue(::testing::ElementsAre(4096, 4096)));
  EXPECT_THAT(resolve({"config=phone\n", "config=phone\n"},
                      {"--config=large_data,phone"}),
              IsOkAndValue(::testing::ElementsAre(16384, 4096)));
  EXPECT_THAT(resolve({"config=phone\n", "config=phone\n"},
                      {"--config=large_data,large_data"}, "2048,unset"),
              IsOkAndValue(::testing::ElementsAre(2048, 16384)));
  EXPECT_THAT(resolve({"config=phone\n", "config=phone\n", "config=phone\n"},
                      {"--config=phone,phone,large_data"}, "unset,2048"),
              IsOkAndValue(::testing::ElementsAre(4096, 2048, 16384)));
}

TEST_F(ConfigFlagPrecedenceTest, Arm32QemuCapsMemoryMbAfterPrecedence) {
  auto resolve = [&](Arch arch, const char* vmm, std::vector<std::string> infos,
                     std::optional<int> guest_mem = std::nullopt,
                     const char* cli_val =
                         nullptr) -> Result<std::vector<int>> {
    gflags::FlagSaver scoped_saver;
    CF_EXPECT(!gflags::SetCommandLineOption("vm_manager", vmm).empty());
    if (cli_val != nullptr) {
      CF_EXPECT(!gflags::SetCommandLineOption("memory_mb", cli_val).empty());
    }
    std::vector<GuestConfig> guests(infos.size());
    for (GuestConfig& g : guests) {
      g.target_arch = arch;
      g.memory_mb = guest_mem;
    }
    ArgsWithAppliedConfig applied = CF_EXPECT(RunApplyConfigFlags(infos));
    VmManagerFlag vm_manager =
        CF_EXPECT(VmManagerFlag::FromGlobalGflags(guests));
    MemoryMbFlag flag =
        CF_EXPECT(MemoryMbFlag::FromGlobalGflags(guests, applied, vm_manager));
    return flag.AsVector();
  };

  // Preset (phone=4096, glasses=1536), guest_config, and explicit CLI all cap
  // values above kMaxArm32QemuMemoryMb for Arch::Arm under QEMU.
  EXPECT_THAT(
      resolve(Arch::Arm, "qemu_cli", {"config=phone\n", "config=glasses\n"}),
      IsOkAndValue(::testing::ElementsAre(kMaxArm32QemuMemoryMb, 1536)));
  EXPECT_THAT(resolve(Arch::Arm, "qemu_cli", {"config=glasses\n"},
                      /*guest_mem=*/4096),
              IsOkAndValue(::testing::ElementsAre(kMaxArm32QemuMemoryMb)));
  EXPECT_THAT(
      resolve(Arch::Arm, "qemu_cli", {"config=glasses\n", "config=glasses\n"},
              std::nullopt, "4096,2048"),
      IsOkAndValue(::testing::ElementsAre(kMaxArm32QemuMemoryMb, 2048)));

  // Non-ARM32 and non-QEMU guests are not capped.
  EXPECT_THAT(resolve(Arch::Arm64, "qemu_cli", {"config=phone\n"}),
              IsOkAndValue(::testing::ElementsAre(4096)));
  EXPECT_THAT(resolve(Arch::Arm, "crosvm", {"config=phone\n"}),
              IsOkAndValue(::testing::ElementsAre(4096)));
}

}  // namespace
}  // namespace cuttlefish
