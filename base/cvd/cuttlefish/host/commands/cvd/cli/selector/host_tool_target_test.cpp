//
// Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/cvd/cli/commands/host_tool_target.h"

#include <string>

#include "android-base/file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/posix/remove.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {

TEST(HostToolTarget, KnownFlags) {
  std::string android_host_out = StringFromEnv("ANDROID_HOST_OUT", "");
  if (android_host_out.empty()) {
    GTEST_SKIP() << "Set ANDROID_HOST_OUT";
  }

  HostToolTarget host_tool_target(android_host_out);
  auto start_bin_name = host_tool_target.GetStartBinName();
  ASSERT_THAT(start_bin_name, IsOk());
  auto daemon_flag = host_tool_target.GetFlagInfo(*start_bin_name, "daemon");

  auto bad_flag = host_tool_target.GetFlagInfo("start", "@never_exist@");

  EXPECT_THAT(daemon_flag, IsOk());
  ASSERT_EQ(daemon_flag->Name(), "daemon");
  ASSERT_TRUE(daemon_flag->Type() == "string" || daemon_flag->Type() == "bool");
  EXPECT_THAT(bad_flag, IsError());
}

TEST(HostToolManager, KnownBins) {
  std::string android_host_out = StringFromEnv("ANDROID_HOST_OUT", "");
  if (android_host_out.empty()) {
    GTEST_SKIP() << "Set ANDROID_HOST_OUT";
  }
  HostToolTarget host_tool_target(android_host_out);

  auto start_bin = host_tool_target.GetStartBinName();
  auto stop_bin = host_tool_target.GetStopBinName();

  EXPECT_THAT(start_bin, IsOk());
  EXPECT_THAT(stop_bin, IsOk());
  ASSERT_TRUE(*start_bin == "cvd_internal_start" || *start_bin == "launch_cvd")
      << "start_bin was " << *start_bin;
  ASSERT_TRUE(*stop_bin == "cvd_internal_stop" || *stop_bin == "stop_cvd")
      << "stop_bin was " << *stop_bin;
}

TEST(HostToolTarget, HostBugreportBinFallback) {
  TemporaryDir temp_dir;
  const std::string bin_dir = std::string(temp_dir.path) + "/bin";
  HostToolTarget target(temp_dir.path);

  EXPECT_THAT(target.GetHostBugreportBinName(), IsError());

  ASSERT_THAT(EnsureDirectoryExists(bin_dir), IsOk());
  EXPECT_THAT(target.GetHostBugreportBinName(), IsError());

  const std::string legacy_bin = bin_dir + "/cvd_host_bugreport";
  ASSERT_THAT(WriteNewFile(legacy_bin, ""), IsOk());
  EXPECT_THAT(target.GetHostBugreportBinName(),
              IsOkAndValue("cvd_host_bugreport"));

  const std::string internal_bin = bin_dir + "/cvd_internal_host_bugreport";
  ASSERT_THAT(WriteNewFile(internal_bin, ""), IsOk());
  EXPECT_THAT(target.GetHostBugreportBinName(),
              IsOkAndValue("cvd_internal_host_bugreport"));

  ASSERT_THAT(RemoveFile(legacy_bin), IsOk());
  EXPECT_THAT(target.GetHostBugreportBinName(),
              IsOkAndValue("cvd_internal_host_bugreport"));
}

}  // namespace cuttlefish
