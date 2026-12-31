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

#include "cuttlefish/host/commands/assemble_cvd/flags/ambient_compute_server_binary.h"

#include <stddef.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/guest_config_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/result/result.h"

DEFINE_string(
    ambient_compute_server_binary, CF_DEFAULTS_AMBIENT_COMPUTE_SERVER_BINARY,
    "Path to the ambient compute server binary. Relative paths are resolved "
    "against the host artifacts directory. Empty disables the server.");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "ambient_compute_server_binary";

}  // namespace

Result<AmbientComputeServerBinaryFlag>
AmbientComputeServerBinaryFlag::FromGlobalGflags(
    const std::vector<GuestConfig>& guest_configs,
    const ArgsWithAppliedConfig& applied_args) {
  const gflags::CommandLineFlagInfo flag_info =
      gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  FromGflags<std::string> result =
      CF_EXPECT(StringFromGlobalGflags(flag_info, kFlagName));
  CF_EXPECT(ApplyGuestConfigDefaults(
      result, guest_configs, applied_args, kFlagName,
      [](const GuestConfig& g) -> std::optional<std::string> {
        if (g.ambient_compute_server_binary.empty()) {
          return std::nullopt;
        }
        return g.ambient_compute_server_binary;
      }));
  return AmbientComputeServerBinaryFlag(std::move(result.values),
                                        result.is_default,
                                        std::move(result.is_default_values));
}

Result<std::string> AmbientComputeServerBinaryFlag::ResolvedForIndex(
    const size_t index) const {
  const std::string binary_arg = ForIndex(index);
  if (binary_arg.empty()) {
    return "";
  }
  const std::string binary_path = binary_arg.front() == '/'
                                      ? binary_arg
                                      : DefaultHostArtifactsPath(binary_arg);
  if (!FileExists(binary_path)) {
    if (IsDefaultForIndex(index)) {
      LOG(WARNING) << "Ambient compute server binary '" << binary_path
                   << "' does not exist; skipping.";
      return "";
    }
    return CF_ERRF("Ambient compute server binary does not exist: '{}'",
                   binary_path);
  }
  CF_EXPECTF(!DirectoryExists(binary_path),
             "Ambient compute server binary is a directory: '{}'", binary_path);
  return binary_path;
}

AmbientComputeServerBinaryFlag::AmbientComputeServerBinaryFlag(
    std::vector<std::string> flag_values, bool is_default,
    std::vector<bool> is_default_values)
    : FlagBase<std::string>(std::move(flag_values), is_default,
                            std::move(is_default_values)) {}

}  // namespace cuttlefish
