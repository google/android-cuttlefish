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

#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "android-base/file.h"
#include "gtest/gtest.h"

#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

Result<std::string> WriteExecutable(absl::string_view dir,
                                    absl::string_view name,
                                    absl::string_view contents) {
  std::string path = absl::StrCat(dir, "/", name);
  CF_EXPECT(WriteNewFile(path, contents, 0755));
  return path;
}

TEST(SecureEnvWeaverTest, DetectsWeaverFlagFromHelpxml) {
  const TemporaryDir temp_dir;

  std::string with_weaver =
      CF_ASSERT(WriteExecutable(temp_dir.path, "with_weaver", R"sh(#!/bin/sh
[ "$1" = "--helpxml" ] || exit 2
[ -f "$CUTTLEFISH_CONFIG_FILE" ] || exit 3
[ "$CUTTLEFISH_INSTANCE" = "1" ] || exit 4
[ -d "$(dirname "$CUTTLEFISH_CONFIG_FILE")/instances/cvd-1/logs" ] || exit 5
cat <<'XML'
<?xml version="1.0"?>
<AllFlags>
<program>secure_env</program>
<flag><name>oemlock_fd_out</name><type>int32</type></flag>
<flag><name>weaver_fd_out</name><type>int32</type></flag>
</AllFlags>
XML
exit 1
)sh"));

  std::string without_weaver =
      CF_ASSERT(WriteExecutable(temp_dir.path, "without_weaver", R"sh(#!/bin/sh
cat <<'XML'
<?xml version="1.0"?>
<AllFlags>
<program>secure_env</program>
<flag><name>oemlock_fd_out</name><type>int32</type></flag>
</AllFlags>
XML
exit 1
)sh"));

  std::string with_prefix =
      CF_ASSERT(WriteExecutable(temp_dir.path, "with_prefix", R"sh(#!/bin/sh
echo "some stray startup output"
cat <<'XML'
<?xml version="1.0"?>
<AllFlags>
<flag><name>weaver_fd_out</name><type>int32</type></flag>
</AllFlags>
XML
exit 1
)sh"));

  EXPECT_TRUE(SecureEnvSupportsWeaver(with_weaver));
  EXPECT_FALSE(SecureEnvSupportsWeaver(without_weaver));
  EXPECT_TRUE(SecureEnvSupportsWeaver(with_prefix));
}

TEST(SecureEnvWeaverTest, ReturnsFalseOnProbeFailure) {
  const TemporaryDir temp_dir;

  std::string invalid_xml =
      CF_ASSERT(WriteExecutable(temp_dir.path, "invalid_xml", R"sh(#!/bin/sh
echo "<?xml version=\"1.0\"?><AllFlags><flag>"
exit 1
)sh"));

  std::string no_xml =
      CF_ASSERT(WriteExecutable(temp_dir.path, "no_xml", R"sh(#!/bin/sh
echo "not xml"
exit 1
)sh"));

  std::string failing =
      CF_ASSERT(WriteExecutable(temp_dir.path, "failing", R"sh(#!/bin/sh
echo "fatal error" >&2
exit 2
)sh"));

  EXPECT_FALSE(SecureEnvSupportsWeaver(invalid_xml));
  EXPECT_FALSE(SecureEnvSupportsWeaver(no_xml));
  EXPECT_FALSE(SecureEnvSupportsWeaver(failing));
  EXPECT_FALSE(
      SecureEnvSupportsWeaver(absl::StrCat(temp_dir.path, "/missing")));
  EXPECT_FALSE(SecureEnvSupportsWeaver(""));
}

}  // namespace
}  // namespace cuttlefish
