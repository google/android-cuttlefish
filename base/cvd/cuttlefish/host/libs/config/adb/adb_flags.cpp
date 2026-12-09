/*
 * Copyright (C) 2018 The Android Open Source Project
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
#include "cuttlefish/host/libs/config/adb/adb_flags.h"

#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/container.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kRunHelp[] =
    "Maintain adb connection by sending 'adb connect' commands to the "
    "server. Only relevant with -adb_mode=tunnel or vsock_tunnel.";
constexpr char kModeHelp[] =
    "Mode for ADB connection."
    "'vsock_tunnel' for a TCP connection tunneled through vsock, "
    "'native_vsock' for a  direct connection to the guest ADB over "
    "vsock, 'vsock_half_tunnel' for a TCP connection forwarded to "
    "the guest ADB server, 'tcp' for a direct TCP connection to the "
    "guest ADB through qemu user-mode networking, "
    "or a comma separated list of types as in "
    "'native_vsock,vsock_half_tunnel'";

std::string FormatAdbModes(const std::set<AdbMode>& modes) {
  if (modes.empty()) {
    return "";
  }
  std::stringstream out;
  for (const AdbMode mode : modes) {
    out << "," << AdbModeToString(mode);
  }
  return out.str().substr(1);  // First comma
}

}  // namespace

Result<AdbConfig> ParseAdbFlags(std::vector<std::string>& args) {
  AdbConfig config;
  // Defaults
#ifdef __linux__
  config.SetModes({AdbMode::VsockHalfTunnel});
#else
  // The vsock devices are only configured on Linux for now.
  config.SetModes({AdbMode::Tcp});
#endif
  bool run_adb_connector = !IsRunningInContainer();
  const Flag run_flag =
      GflagsCompatFlag("run_adb_connector", run_adb_connector);
  Flag mode_flag = Flag::StringFlag("adb_mode").Help(kModeHelp);
  mode_flag.Getter([&config]() { return FormatAdbModes(config.Modes()); });
  mode_flag.Setter([&config](absl::string_view arg) -> Result<void> {
    // TODO(schuffelen): Error on unknown types?
    std::set<AdbMode> modes;
    for (const absl::string_view mode : absl::StrSplit(arg, ',')) {
      modes.insert(StringToAdbMode(mode));
    }
    config.SetModes(std::move(modes));
    return {};
  });
  CF_EXPECT(ConsumeFlags({run_flag, mode_flag}, args),
            "Failed to parse adb config flags");
  config.SetRunConnector(run_adb_connector);

  std::set<AdbMode> adb_modes_check = config.Modes();
  adb_modes_check.erase(AdbMode::Unknown);
  if (adb_modes_check.empty()) {
    LOG(INFO) << "ADB not enabled";
  }

  return config;
}

void WriteAdbFlagsHelpXml(const AdbConfig& config, std::ostream& out) {
  bool run = config.RunConnector();
  const Flag run_flag =
      GflagsCompatFlag("run_adb_connector", run).Help(kRunHelp);
  const Flag mode_flag =
      Flag::StringFlag("adb_mode").Help(kModeHelp).Getter([&config]() {
        return FormatAdbModes(config.Modes());
      });
  WriteGflagsCompatXml({run_flag, mode_flag}, out);
}

}  // namespace cuttlefish
