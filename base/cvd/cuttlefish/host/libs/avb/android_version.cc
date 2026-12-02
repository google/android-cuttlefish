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

#include "cuttlefish/host/libs/avb/android_version.h"

#include <memory>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/host/libs/avb/parser.h"
#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

// Matches `[1-9][0-9]*([.][0-9]+)*`.
bool IsValidAndroidVersion(const absl::string_view version) {
  if (version.empty() || version.front() < '1' || version.front() > '9') {
    return false;
  }
  for (const absl::string_view part : absl::StrSplit(version, '.')) {
    if (part.empty()) {
      return false;
    }
    for (const char c : part) {
      if (c < '0' || c > '9') {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

Result<std::string> ReadAndroidVersion(ReaderSeeker& boot_image) {
  const AvbParser avb_parser = CF_EXPECT(AvbParser::Parse(boot_image));
  const Result<std::string> os_version =
      avb_parser.LookupProperty("com.android.build.boot.os_version");
  // If the OS version is "None", or the prop does not exist, it wasn't set
  // when the boot image was made.
  if (!os_version.has_value() || *os_version == "None") {
    VLOG(1) << "Could not extract os version from boot image. "
               "Defaulting to 0.0.0.";
    return "0.0.0";
  }
  CF_EXPECTF(IsValidAndroidVersion(*os_version),
             "Version string is not a valid version: '{}'", *os_version);
  return *os_version;
}

Result<std::string> ReadAndroidVersion(
    ReadFilesystem& fs, const absl::string_view boot_image_path) {
  const std::unique_ptr<ReaderSeeker> boot_image =
      CF_EXPECT(fs.OpenReadOnly(boot_image_path));
  CF_EXPECT(boot_image != nullptr);
  return CF_EXPECT(ReadAndroidVersion(*boot_image));
}

}  // namespace cuttlefish
