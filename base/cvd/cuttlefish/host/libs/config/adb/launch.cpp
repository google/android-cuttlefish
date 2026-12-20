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
#include "cuttlefish/host/libs/config/adb/launch.h"

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/kernel_log_monitor/kernel_log_server.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/metrics/host/invoker.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class AdbHelper {
 public:
  AdbHelper(const CuttlefishConfig::InstanceSpecific& instance,
            const AdbConfig& config)
      : instance_(instance), config_(config) {}

  bool ModeEnabled(const AdbMode& mode) const {
    return config_.Modes().count(mode) > 0;
  }

  std::string ConnectorTcpArg() const {
    return "127.0.0.1:" + std::to_string(instance_.adb_host_port());
  }

  std::string LegacyConnectorTcpArg() const {
    return "0.0.0.0:" + std::to_string(instance_.adb_host_port());
  }

  std::string ConnectorVsockArg() const {
    return "vsock:" + std::to_string(instance_.vsock_guest_cid()) + ":5555";
  }

  bool VsockTunnelEnabled() const {
    return instance_.vsock_guest_cid() > 2 && ModeEnabled(AdbMode::VsockTunnel);
  }

  bool VsockHalfTunnelEnabled() const {
    return instance_.vsock_guest_cid() > 2 &&
           ModeEnabled(AdbMode::VsockHalfTunnel);
  }

  bool TcpConnectorEnabled() const {
    const bool vsock_tunnel = VsockTunnelEnabled();
    const bool vsock_half_tunnel = VsockHalfTunnelEnabled();
    const bool tcp = ModeEnabled(AdbMode::Tcp);
    return config_.RunConnector() && (vsock_tunnel || vsock_half_tunnel || tcp);
  }

  bool VsockConnectorEnabled() const {
    return config_.RunConnector() && ModeEnabled(AdbMode::NativeVsock);
  }

 private:
  const CuttlefishConfig::InstanceSpecific instance_;
  const AdbConfig& config_;
};

}  // namespace

Result<std::vector<MonitorCommand>> AdbCommands(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const AdbConfig& adb_config,
    const std::function<Result<SharedFD>()>& create_kernel_log_pipe) {
  std::vector<MonitorCommand> commands;
  const AdbHelper helper(instance, adb_config);

  if (helper.TcpConnectorEnabled() || helper.VsockConnectorEnabled()) {
    std::set<std::string> addresses;

    if (helper.TcpConnectorEnabled()) {
      addresses.insert(helper.ConnectorTcpArg());
      // TODO(b/556848408): Downstream infra expects serial 0.0.0.0:port
      // connected.
      if (GetInvoker() == Invoker::HostOrchestrator) {
        addresses.insert(helper.LegacyConnectorTcpArg());
      }
    }

    if (helper.VsockConnectorEnabled()) {
      addresses.insert(helper.ConnectorVsockArg());
    }

    if (!addresses.empty()) {
      Command adb_connector(AdbConnectorBinary());
      std::string address_arg = "--addresses=";
      for (const std::string& arg : addresses) {
        address_arg += arg + ",";
      }
      address_arg.pop_back();
      adb_connector.AddParameter(address_arg);
      commands.emplace_back(std::move(adb_connector));
    }
  }

  const bool vsock_tunnel_enabled = helper.VsockTunnelEnabled();
  const bool vsock_half_tunnel_enabled = helper.VsockHalfTunnelEnabled();
  CF_EXPECT(!vsock_half_tunnel_enabled || !vsock_tunnel_enabled,
            "Up to one of vsock_tunnel or vsock_half_tunnel is allowed.");
  if (vsock_tunnel_enabled || vsock_half_tunnel_enabled) {
    const SharedFD kernel_log_pipe = CF_EXPECT(create_kernel_log_pipe());

    Command adb_tunnel(SocketVsockProxyBinary());
    adb_tunnel.AddParameter("--vhost_user_vsock=", instance.vhost_user_vsock());
    adb_tunnel.AddParameter("--events_fd=", kernel_log_pipe);
    adb_tunnel.AddParameter("--start_event_id=", monitor::Event::AdbdStarted);
    adb_tunnel.AddParameter("--stop_event_id=",
                            monitor::Event::FastbootStarted);
    // We assume that snapshots are always taken after ADBD has started. That
    // means the start event will never come for a restored device, so we pass
    // a flag to the proxy to allow it to alter its behavior.
    if (IsRestoring(config)) {
      adb_tunnel.AddParameter("--restore=true");
    }
    adb_tunnel.AddParameter("--server_type=tcp");
    adb_tunnel.AddParameter("--server_tcp_port=", instance.adb_host_port());

    if (vsock_tunnel_enabled) {
      /**
       * This socket_vsock_proxy (a.k.a. sv proxy) runs on the host. It assumes
       * that another sv proxy runs inside the guest. see:
       * shared/config/init.vendor.rc The sv proxy in the guest exposes
       * vsock:cid:6520 across the cuttlefish instances in multi-tenancy. cid is
       * different per instance.
       *
       * This host sv proxy should cooperate with the guest sv proxy. Thus, one
       * end of the tunnel is vsock:cid:6520 regardless of instance number.
       * Another end faces the host adb daemon via tcp. Thus, the server type is
       * tcp here. The tcp port differs from instance to instance, and is
       * instance.adb_host_port()
       *
       */
      adb_tunnel.AddParameter("--client_type=vsock");
      adb_tunnel.AddParameter("--client_vsock_port=6520");
    } else {
      /*
       * This socket_vsock_proxy (a.k.a. sv proxy) runs on the host, and
       * cooperates with the adbd inside the guest. See this file:
       *  shared/device.mk, especially the line says "persist.adb.tcp.port="
       *
       * The guest adbd is listening on vsock:cid:5555 across cuttlefish
       * instances. Sv proxy faces the host adb daemon via tcp. The server type
       * should be therefore tcp, and the port should differ from instance to
       * instance and be equal to instance.adb_host_port()
       */
      adb_tunnel.AddParameter("--client_type=vsock");
      adb_tunnel.AddParameter("--client_vsock_port=", 5555);
    }

    adb_tunnel.AddParameter("--client_vsock_id=", instance.vsock_guest_cid());
    adb_tunnel.AddParameter("--label=", "adb");
    commands.emplace_back(std::move(adb_tunnel));
  }

  return commands;
}

}  // namespace cuttlefish
