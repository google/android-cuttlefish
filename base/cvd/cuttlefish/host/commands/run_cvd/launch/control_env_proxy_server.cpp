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

#include "cuttlefish/host/commands/run_cvd/launch/control_env_proxy_server.h"

#include <utility>

#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"

namespace cuttlefish {

MonitorCommand ControlEnvProxyServerCommand(
    const CuttlefishConfig::InstanceSpecific& instance,
    GrpcSocketCreator& grpc_socket) {
  Command command(ControlEnvProxyServerBinary());
  command.AddParameter("--grpc_uds_path=",
                       grpc_socket.CreateGrpcSocket("ControlEnvProxyServer"));
  command.AddParameter("--grpc_socket_path=", instance.grpc_socket_path());
  return MonitorCommand(std::move(command));
}

}  // namespace cuttlefish
