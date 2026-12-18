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

#include "cuttlefish/host/commands/assemble_cvd/flags/enable_vhal_proxy_server.h"

#include <utility>
#include <vector>

#include "gflags/gflags.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/guest_config_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

DEFINE_string(enable_vhal_proxy_server,
              CF_DEFAULTS_ENABLE_VHAL_PROXY_SERVER ? "true" : "false",
              "Enable the vhal proxy service on the host.");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "enable_vhal_proxy_server";

}  // namespace

Result<EnableVhalProxyServerFlag> EnableVhalProxyServerFlag::FromGlobalGflags(
    const std::vector<GuestConfig>& guest_configs,
    const ArgsWithAppliedConfig& applied_args) {
  const gflags::CommandLineFlagInfo flag_info =
      gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  FromGflags<bool> result =
      CF_EXPECT(BoolFromGlobalGflags(flag_info, kFlagName));
  CF_EXPECT(ApplyGuestConfigDefaults(
      result, guest_configs, applied_args, kFlagName,
      [](const GuestConfig& g) { return g.vhal_proxy_server_enabled; }));
  return EnableVhalProxyServerFlag(std::move(result.values), result.is_default,
                                   std::move(result.is_default_values));
}

EnableVhalProxyServerFlag::EnableVhalProxyServerFlag(
    std::vector<bool> flag_values, bool is_default,
    std::vector<bool> is_default_values)
    : FlagBase<bool>(std::move(flag_values), is_default,
                     std::move(is_default_values)) {}

}  // namespace cuttlefish
