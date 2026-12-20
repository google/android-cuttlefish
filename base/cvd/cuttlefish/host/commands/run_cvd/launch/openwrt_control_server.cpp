//
// Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/openwrt_control_server.h"

#include <optional>
#include <utility>

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"

namespace cuttlefish {

std::optional<MonitorCommand> OpenwrtControlServerCommand(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    GrpcSocketCreator& grpc_socket) {
  if (!environment.enable_wifi()) {
    return std::nullopt;
  }

  // TODO(b/288987294) Remove dependency to first_instance config when moving
  // OpenWrt to run_env is completed.
  const CuttlefishConfig::InstanceSpecific first_instance =
      config.Instances()[0];

  Command openwrt_control_server_cmd(OpenwrtControlServerBinary());
  openwrt_control_server_cmd.AddParameter(
      "--grpc_uds_path=", grpc_socket.CreateGrpcSocket("OpenwrtControlServer"));
  openwrt_control_server_cmd.AddParameter(
      "--bridged_wifi_tap=", first_instance.use_bridged_wifi_tap());
  openwrt_control_server_cmd.AddParameter("--webrtc_device_id=",
                                          first_instance.webrtc_device_id());
  openwrt_control_server_cmd.AddParameter("--launcher_log_path=",
                                          first_instance.launcher_log_path());
  openwrt_control_server_cmd.AddParameter(
      "--openwrt_log_path=",
      AbsolutePath(first_instance.PerInstanceLogPath(kLogNameCrosvmOpenWrt)));

  return MonitorCommand(std::move(openwrt_control_server_cmd));
}

}  // namespace cuttlefish
