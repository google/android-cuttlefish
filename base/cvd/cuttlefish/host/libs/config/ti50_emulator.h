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

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/io/filesystem.h"

namespace cuttlefish {

// Legacy support only for older 3-stage Ti50 emulator bundles
// (`ti50-emulator-kernel`) that predate the standalone `ti50a-emulator` binary.
// Unused on new emulator builds.
//
// Do not extend this check for new features: gate any future Ti50 CLI or
// protocol changes on a feature flag in `guest_config.proto`
// (`cuttlefish-guest-config.txtpb`), added when the first such feature lands.
bool IsLegacyTi50Emulator(absl::string_view ti50_emulator_path,
                          ReadFilesystem& fs);

// Returns the per-instance Ti50 emulator directory under `instance_dir`, or a
// path inside it when `file_name` is non-empty.
std::string PerInstanceTi50Path(
    const CuttlefishConfig::InstanceSpecific& instance,
    absl::string_view file_name = "");

}  // namespace cuttlefish
