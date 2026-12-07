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

#include "cuttlefish/host/commands/cvd/cli/commands/x86_fsrm_workaround.h"

#include <string>

#include "absl/strings/string_view.h"
#include "gtest/gtest.h"

namespace cuttlefish {
namespace {

TEST(X86FsrmWorkaroundTest, AppendClearCpuidFsrm) {
  const struct {
    absl::string_view input;
    absl::string_view expected;
  } cases[] = {
      {"", "clearcpuid=580"},
      {"  \t ", "clearcpuid=580"},
      {"quiet foo=bar", "quiet foo=bar clearcpuid=580"},
      {"clearcpuid", "clearcpuid clearcpuid=580"},
      {"clearcpuid=580", "clearcpuid=580"},
      {"clearcpuid=5800", "clearcpuid=5800,580"},
      {"foo=1 clearcpuid=123 bar=2", "foo=1 clearcpuid=123,580 bar=2"},
      {"clearcpuid=580 clearcpuid=123", "clearcpuid=580 clearcpuid=123,580"},
      {"clearcpuid=", "clearcpuid=580"},
      {"clearcpuid=123,", "clearcpuid=123,580"},
  };
  for (const auto& tc : cases) {
    const std::string once = AppendClearCpuidFsrm(tc.input);
    EXPECT_EQ(once, tc.expected) << "input: '" << tc.input << "'";
    EXPECT_EQ(AppendClearCpuidFsrm(once), tc.expected);
  }
}

TEST(X86FsrmWorkaroundTest, IsAffectedX86FsrmKernelVersion) {
  for (const absl::string_view v :
       {"5.6.0", "5.10.101-android12-9-g123", "5.15.170-android13-8",
        "6.1.68-android14-11", "6.3-rc1"}) {
    EXPECT_TRUE(IsAffectedX86FsrmKernelVersion(v)) << v;
  }
  for (const absl::string_view v :
       {"", "5", "5.", ".10", "+5.10", "5.-1", "5.4.134-android11", "5.5.19",
        "6.4.0", "6.4-rc1", "6.6.30-android15", "6.12.38", "6.18.39",
        "7.3.0"}) {
    EXPECT_FALSE(IsAffectedX86FsrmKernelVersion(v)) << v;
  }
}

}  // namespace
}  // namespace cuttlefish
