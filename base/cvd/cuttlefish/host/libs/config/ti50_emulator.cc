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

#include "cuttlefish/host/libs/config/ti50_emulator.h"

#include <stddef.h>

#include <string>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/io/filesystem.h"

namespace cuttlefish {

bool IsLegacyTi50Emulator(absl::string_view ti50_emulator_path,
                          ReadFilesystem& fs) {
  if (ti50_emulator_path.empty()) {
    return false;
  }
  const size_t slash = ti50_emulator_path.rfind('/');
  const absl::string_view filename = slash == absl::string_view::npos
                                         ? ti50_emulator_path
                                         : ti50_emulator_path.substr(slash + 1);
  if (filename.empty() || filename == "." || filename == "..") {
    return false;
  }
  absl::string_view dir;
  if (slash != absl::string_view::npos) {
    dir = ti50_emulator_path.substr(0, slash + 1);
    while (dir.size() > 1 && dir[dir.size() - 2] == '/') {
      dir.remove_suffix(1);
    }
  }
  if (fs.OpenReadOnly(absl::StrCat(dir, "ti50a-emulator")).has_value()) {
    return false;
  }
  return fs.OpenReadOnly(absl::StrCat(dir, "ti50-emulator-kernel")).has_value();
}

std::string PerInstanceTi50Path(
    const CuttlefishConfig::InstanceSpecific& instance,
    absl::string_view file_name) {
  if (file_name.empty()) {
    return instance.PerInstancePath(kTi50DirName);
  }
  return instance.PerInstancePath(absl::StrCat(kTi50DirName, "/", file_name));
}

}  // namespace cuttlefish
