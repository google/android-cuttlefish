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

#include "cuttlefish/host/libs/config/secure_env_weaver.h"

#include <stddef.h>

#include <memory>
#include <string>

#include "absl/strings/string_view.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/io/in_memory_fs.h"
#include "cuttlefish/io/reader_writer_seeker.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using namespace std::string_literals;

void WriteFile(InMemoryFilesystem& fs, absl::string_view path,
               absl::string_view contents) {
  std::unique_ptr<ReaderWriterSeeker> writer = CF_ASSERT(fs.CreateFile(path));
  ASSERT_THAT(WriteExact(*writer, contents), IsOk());
}

TEST(SecureEnvWeaverTest, DetectsWeaverFlag) {
  InMemoryFilesystem fs;
  WriteFile(fs, "/bin/with_weaver",
            "\x7f"
            "ELF\0keymint_fd_out\0weaver_fd_out\0"s);
  WriteFile(fs, "/bin/without_weaver",
            "\x7f"
            "ELF\0keymint_fd_out\0oemlock_fd_out\0"s);
  WriteFile(fs, "/bin/empty", "");

  EXPECT_TRUE(SecureEnvSupportsWeaver("/bin/with_weaver", fs));
  EXPECT_FALSE(SecureEnvSupportsWeaver("/bin/without_weaver", fs));
  EXPECT_FALSE(SecureEnvSupportsWeaver("/bin/empty", fs));
  EXPECT_TRUE(SecureEnvSupportsWeaver("/bin/missing", fs));
  EXPECT_TRUE(SecureEnvSupportsWeaver("", fs));
}

TEST(SecureEnvWeaverTest, DetectsWeaverFlagAcrossChunkBoundary) {
  InMemoryFilesystem fs;
  constexpr size_t kBoundary = 64 * 1024;
  std::string straddling(kBoundary - 6, 'A');
  straddling.append("weaver_fd_out");
  straddling.append(64, 'B');
  WriteFile(fs, "/bin/straddle", straddling);
  WriteFile(fs, "/bin/large_without", std::string(kBoundary * 2, 'Z'));

  EXPECT_TRUE(SecureEnvSupportsWeaver("/bin/straddle", fs));
  EXPECT_FALSE(SecureEnvSupportsWeaver("/bin/large_without", fs));
}

}  // namespace
}  // namespace cuttlefish
