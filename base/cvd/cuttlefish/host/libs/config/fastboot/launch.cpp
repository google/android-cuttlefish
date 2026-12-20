/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include "cuttlefish/host/libs/config/fastboot/launch.h"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/kernel_log_monitor/kernel_log_server.h"
#include "cuttlefish/host/libs/config/boot_flow.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::vector<MonitorCommand>> FastbootCommands(
    const CuttlefishConfig::InstanceSpecific& instance,
    const FastbootConfig& fastboot_config,
    const std::function<Result<SharedFD>()>& create_kernel_log_pipe) {
  std::vector<MonitorCommand> commands;
  const BootFlow boot_flow = instance.boot_flow();
  const bool is_android_boot =
      boot_flow == BootFlow::Android || boot_flow == BootFlow::AndroidEfiLoader;
  if (!is_android_boot || !fastboot_config.ProxyFastboot()) {
    return commands;
  }

  const SharedFD kernel_log_pipe = CF_EXPECT(create_kernel_log_pipe());
  const std::string ethernet_host =
      instance.ethernet_ipv6() + "%" + instance.ethernet_bridge_name();

  Command tunnel(SocketVsockProxyBinary());
  tunnel.AddParameter("--events_fd=", kernel_log_pipe);
  tunnel.AddParameter("--start_event_id=", monitor::Event::FastbootStarted);
  tunnel.AddParameter("--stop_event_id=", monitor::Event::AdbdStarted);
  tunnel.AddParameter("--server_type=", "tcp");
  tunnel.AddParameter("--server_tcp_port=", instance.fastboot_host_port());
  tunnel.AddParameter("--client_type=", "tcp");
  tunnel.AddParameter("--client_tcp_host=", ethernet_host);
  tunnel.AddParameter("--client_tcp_port=", "5554");
  tunnel.AddParameter("--label=", "fastboot");

  commands.emplace_back(std::move(tunnel));
  return commands;
}

}  // namespace cuttlefish
