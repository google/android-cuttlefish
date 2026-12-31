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

#include "cuttlefish/host/commands/assemble_cvd/flags/ambient_compute_server_binary.h"

#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "gflags/gflags.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/apply_config_flags.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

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

void TouchFile(const fs::path& path) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path);
  ASSERT_TRUE(out.good());
}

Result<ArgsWithAppliedConfig> DefaultAppliedArgs() {
  const gflags::FlagSaver saver;
  CF_EXPECT(!gflags::SetCommandLineOption("system_image_dir", "/nonexistent")
                 .empty());
  const SystemImageDirFlag sys_dir =
      CF_EXPECT(SystemImageDirFlag::FromGlobalGflags());
  return ApplyConfigFlags(sys_dir, {});
}

class AmbientComputeServerBinaryFlagTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    root_ = fs::path(testing::TempDir()) /
            (std::string("ambient_compute_flag_") + info->name());
    fs::remove_all(root_);
    host_out_ = root_ / "host";
    fs::create_directories(host_out_);
    env_ =
        std::make_unique<ScopedEnvVar>("ANDROID_HOST_OUT", host_out_.string());
  }

  void TearDown() override {
    env_.reset();
    fs::remove_all(root_);
  }

  gflags::FlagSaver flag_saver_;
  fs::path root_;
  fs::path host_out_;
  std::unique_ptr<ScopedEnvVar> env_;
};

TEST_F(AmbientComputeServerBinaryFlagTest, DefaultDisabled) {
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  std::vector<GuestConfig> guest_configs(1);

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsOkAndValue(""));
}

TEST_F(AmbientComputeServerBinaryFlagTest, GuestConfigMissingBinarySkips) {
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[1].ambient_compute_server_binary = "bin/missing_server";

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsOkAndValue(""));
  EXPECT_THAT(flag.ResolvedForIndex(1), IsOkAndValue(""));
}

TEST_F(AmbientComputeServerBinaryFlagTest,
       GuestConfigRelativeAndAbsolutePathsResolve) {
  const fs::path rel_binary = host_out_ / "bin/example_server";
  const fs::path abs_binary = root_ / "custom_server";
  TouchFile(rel_binary);
  TouchFile(abs_binary);

  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[0].ambient_compute_server_binary = "bin/example_server";
  guest_configs[1].ambient_compute_server_binary = abs_binary.string();

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsOkAndValue(rel_binary.string()));
  EXPECT_THAT(flag.ResolvedForIndex(1), IsOkAndValue(abs_binary.string()));
}

TEST_F(AmbientComputeServerBinaryFlagTest, ExplicitCliMissingBinaryFails) {
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  ASSERT_FALSE(gflags::SetCommandLineOption("ambient_compute_server_binary",
                                            "bin/missing_server")
                   .empty());
  std::vector<GuestConfig> guest_configs(1);

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsError());
}

TEST_F(AmbientComputeServerBinaryFlagTest, DirectoryPathFails) {
  const fs::path dir = host_out_ / "bin";
  fs::create_directories(dir);

  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  std::vector<GuestConfig> guest_configs(1);
  guest_configs[0].ambient_compute_server_binary = "bin";

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsError());
}

TEST_F(AmbientComputeServerBinaryFlagTest,
       ExplicitEmptyCliDisablesGuestDefault) {
  const fs::path rel_binary = host_out_ / "bin/example_server";
  TouchFile(rel_binary);

  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  ASSERT_FALSE(gflags::SetCommandLineOption("ambient_compute_server_binary", "")
                   .empty());
  std::vector<GuestConfig> guest_configs(1);
  guest_configs[0].ambient_compute_server_binary = "bin/example_server";

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsOkAndValue(""));
}

TEST_F(AmbientComputeServerBinaryFlagTest,
       PerInstanceUnsetSkipsMissingGuestWhileExplicitCliFails) {
  const ArgsWithAppliedConfig applied = CF_ASSERT(DefaultAppliedArgs());
  ASSERT_FALSE(gflags::SetCommandLineOption("ambient_compute_server_binary",
                                            "unset,/nonexistent/server")
                   .empty());
  std::vector<GuestConfig> guest_configs(2);
  guest_configs[0].ambient_compute_server_binary = "bin/missing_server";
  guest_configs[1].ambient_compute_server_binary = "bin/missing_server";

  const AmbientComputeServerBinaryFlag flag = CF_ASSERT(
      AmbientComputeServerBinaryFlag::FromGlobalGflags(guest_configs, applied));
  EXPECT_THAT(flag.ResolvedForIndex(0), IsOkAndValue(""));
  EXPECT_THAT(flag.ResolvedForIndex(1), IsError());
}

}  // namespace
}  // namespace cuttlefish
