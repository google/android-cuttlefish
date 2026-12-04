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
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace cuttlefish {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

struct CmdlineCase {
  absl::string_view input;
  absl::string_view expected;
};

TEST(KernelCmdlineTest, ParsesAndFormatsTokensAndQuotes) {
  EXPECT_THAT(ParseKernelCmdline(""), IsEmpty());
  EXPECT_THAT(ParseKernelCmdline("  \t\v\f\r\n "), IsEmpty());

  const std::vector<KernelCmdlineArg> parsed = ParseKernelCmdline(
      "quiet foo=bar  msg=\"a   b\" empty= quoted_empty=\"\" \"raw=val x\"");
  EXPECT_THAT(
      parsed,
      ElementsAre(
          KernelCmdlineArg{.key = "quiet"},
          KernelCmdlineArg{.key = "foo", .value = "bar"},
          KernelCmdlineArg{.key = "msg", .value = "a   b", .quoted = true},
          KernelCmdlineArg{.key = "empty", .value = ""},
          KernelCmdlineArg{.key = "quoted_empty", .value = "", .quoted = true},
          KernelCmdlineArg{.key = "\"raw=val x\""}));
  EXPECT_EQ(
      FormatKernelCmdline(parsed),
      "quiet foo=bar msg=\"a   b\" empty= quoted_empty=\"\" \"raw=val x\"");
}

TEST(KernelCmdlineTest, AppendClearCpuidFsrmMergesAndIsIdempotent) {
  const CmdlineCase cases[] = {
      {"", "clearcpuid=580"},
      {"   \t\v ", "clearcpuid=580"},
      {"quiet", "quiet clearcpuid=580"},
      {"clearcpuid", "clearcpuid clearcpuid=580"},
      {"foo=bar", "foo=bar clearcpuid=580"},
      {"foo=bar ", "foo=bar clearcpuid=580"},
      {"clearcpuid=580", "clearcpuid=580"},
      {"clearcpuid=5800", "clearcpuid=5800,580"},
      {"foo=1 clearcpuid=123 bar=2", "foo=1 clearcpuid=123,580 bar=2"},
      {"clearcpuid=580 clearcpuid=123", "clearcpuid=580 clearcpuid=123,580"},
      {"clearcpuid=", "clearcpuid=580"},
      {"clearcpuid=123,", "clearcpuid=123,580"},
      {"foo=\"a   b\"  bar=1", "foo=\"a   b\" bar=1 clearcpuid=580"},
      {"foo=\"bar clearcpuid=123\"",
       "foo=\"bar clearcpuid=123\" clearcpuid=580"},
      {"clearcpuid=\"123\"", "clearcpuid=\"123,580\""},
      {"clearcpuid=\"580\"", "clearcpuid=\"580\""},
      {"clearcpuid=\"123", "clearcpuid=\"123,580"},
  };
  for (const CmdlineCase& tc : cases) {
    const std::string once = AppendClearCpuidFsrm(tc.input);
    EXPECT_EQ(once, tc.expected) << "input: '" << tc.input << "'";
    EXPECT_EQ(AppendClearCpuidFsrm(once), tc.expected);
  }

  std::string long_cmdline;
  for (int i = 0; i < 200; ++i) {
    if (i > 0) {
      long_cmdline.push_back(' ');
    }
    absl::StrAppend(&long_cmdline, "k", i, "=v", i);
  }
  EXPECT_EQ(AppendClearCpuidFsrm(long_cmdline),
            absl::StrCat(long_cmdline, " clearcpuid=580"));
}

}  // namespace
}  // namespace cuttlefish
