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

#include "cuttlefish/posix/stat.h"

#include <errno.h>
#include <sys/stat.h>

#include <string>

#include "android-base/file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/error_type.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

using ::testing::AllOf;
using ::testing::HasSubstr;

TEST(StatTest, MissingFileErrorIncludesPathAndStrError) {
  const TemporaryDir dir;
  const std::string missing = std::string(dir.path) + "/missing";

  const Result<struct stat, int> stat_res = Stat(missing);
  ASSERT_FALSE(stat_res.has_value());
  EXPECT_EQ(stat_res.error().Value(), ENOENT);
  EXPECT_THAT(StackTraceError<void>(stat_res.error()).Message(),
              AllOf(HasSubstr(missing), HasSubstr(StrError(ENOENT))));

  const Result<struct stat, int> lstat_res = Lstat(missing);
  ASSERT_FALSE(lstat_res.has_value());
  EXPECT_EQ(lstat_res.error().Value(), ENOENT);
  EXPECT_THAT(StackTraceError<void>(lstat_res.error()).Message(),
              AllOf(HasSubstr(missing), HasSubstr(StrError(ENOENT))));
}

TEST(StatTest, RegularFileAndSymlink) {
  const TemporaryDir dir;
  const std::string target = std::string(dir.path) + "/target.txt";
  ASSERT_TRUE(android::base::WriteStringToFile("hello", target));
  const std::string link = std::string(dir.path) + "/link.txt";
  CF_ASSERT(Symlink(target, link));

  const struct stat file_st = CF_ASSERT(Stat(target));
  EXPECT_TRUE(S_ISREG(file_st.st_mode));

  const struct stat link_st = CF_ASSERT(Stat(link));
  EXPECT_TRUE(S_ISREG(link_st.st_mode));

  const struct stat lstat_st = CF_ASSERT(Lstat(link));
  EXPECT_TRUE(S_ISLNK(lstat_st.st_mode));
}

}  // namespace
}  // namespace cuttlefish
