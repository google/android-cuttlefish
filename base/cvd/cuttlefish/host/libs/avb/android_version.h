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

#pragma once

#include <string>

#include "absl/strings/string_view.h"

#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

// Reads `com.android.build.boot.os_version` from a boot image's AVB footer.
// Returns "0.0.0" if the property is absent or "None".
Result<std::string> ReadAndroidVersion(ReaderSeeker& boot_image);
Result<std::string> ReadAndroidVersion(ReadFilesystem& fs,
                                       absl::string_view boot_image_path);

}  // namespace cuttlefish
