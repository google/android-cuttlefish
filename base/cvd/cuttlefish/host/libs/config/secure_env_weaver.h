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

#include "absl/strings/string_view.h"

#include "cuttlefish/io/filesystem.h"

namespace cuttlefish {

// Checks whether the `secure_env` binary at `secure_env_path` supports the
// Weaver TA (`--weaver_fd_out`).
//
// Returns `false` only when `secure_env_path` is readable and confirmed to
// lack the `weaver_fd_out` flag string (e.g. older `cvd-host_package` binaries
// or the oemlock-only Bazel `secure_env`). Returns `true` when Weaver support
// is detected or when `secure_env_path` cannot be inspected, so missing or
// unreadable paths do not silently disable Weaver.
bool SecureEnvSupportsWeaver(absl::string_view secure_env_path,
                             ReadFilesystem& fs);

}  // namespace cuttlefish
