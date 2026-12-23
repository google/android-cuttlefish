//
// Copyright (C) 2022 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/netsim_server.h"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/files/create_or_reuse_and_drain_fifo.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// NetsimServer launches netsim server with fifos for radio HALs.
//
// netsimd -s '{devices:[
//  {"name":"0.0.0.0:5000", "chips":[
//    {"kind":"BLUETOOTH", "fdIn":10, "fdOut":11}],
//   "device_kind": {
//     "name":"0.0.0.0:5000", "kind":"CUTTLEFISH"}},
//  {"name":"0.0.0.0:5010", "chips":[
//    {"kind":"BLUETOOTH", "fdIn":14, "fdOut":15}],
//   "device_kind": {
//     "name":"0.0.0.0:5010", "kind":"CUTTLEFISH"}}]}

class Chip {
 public:
  SharedFD fd_in;
  SharedFD fd_out;
  SharedFD vsock_fd;
  int sim_type = 1;

  explicit Chip(std::string kind) : kind_(std::move(kind)) {}

  // Append the chip information as Json to the command.
  void Append(Command& c) const {
    if (vsock_fd->IsOpen()) {
      c.AppendToLastParameter(R"({"kind":")", kind_, R"(","vsockFd":)",
                              vsock_fd);
    } else {
      c.AppendToLastParameter(R"({"kind":")", kind_, R"(","fdIn":)", fd_in,
                              R"(,"fdOut":)", fd_out);
    }
    if (kind_ == "CELLULAR") {
      c.AppendToLastParameter(R"(,"simType":)", std::to_string(sim_type));
    }
    c.AppendToLastParameter("}");
  }

 private:
  std::string kind_;
};

class Device {
 public:
  explicit Device(std::string name) : name_(std::move(name)) {}

  void Append(Command& c) const {
    c.AppendToLastParameter(R"({"name":")", name_, R"(","chips":[)");
    for (size_t i = 0; i < chips.size(); ++i) {
      chips[i].Append(c);
      if (chips.size() - i > 1) {
        c.AppendToLastParameter(",");
      }
    }
    c.AppendToLastParameter(R"(],"device_info":{"name":")", name_,
                            R"(", "kind":"CUTTLEFISH"}})");
  }

  std::vector<Chip> chips;

 private:
  std::string name_;
};

Result<SharedFD> MakeFifo(const CuttlefishConfig::InstanceSpecific& instance,
                          const char* relative_path) {
  const std::string path = instance.PerInstanceInternalPath(relative_path);
  return CF_EXPECT(CreateOrReuseAndDrainFifo(path, 0660));
}

void AddDevicesParameter(Command& c, const std::vector<Device>& devices) {
  c.AddParameter(R"({"devices":[)");
  for (size_t i = 0; i < devices.size(); ++i) {
    devices[i].Append(c);
    if (devices.size() - i > 1) {
      c.AppendToLastParameter(",");
    }
  }
  c.AppendToLastParameter("]}");
}

bool IsPrimaryNetsim(const CuttlefishConfig& config) {
  return config.netsim_connector_instance_num() == config.netsim_instance_num();
}

}  // namespace

bool ShouldPassCasimirRfPath(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  // TODO(b/589934476): Remove temporary compatibility socket once callers
  // migrate off raw RF framing. Guard on !instance.start_casimir() so netsimd
  // does not contend with standalone Casimir in mixed multi-instance launches
  // (e.g., --enable_host_nfc=false --netsim_nfc=true,false).
  return EnableNetsimNfc(config) && !instance.start_casimir() &&
         IsPrimaryNetsim(config);
}

Result<std::vector<MonitorCommand>> NetsimServerCommands(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance,
    GrpcSocketCreator& grpc_socket) {
  std::vector<MonitorCommand> commands;
  if (!instance.start_netsim()) {
    return commands;
  }

  const std::string netsimd_path = HostBinaryPath("netsimd");
  CF_EXPECT(FileExists(netsimd_path),
            "Failed to find netsimd binary: " << netsimd_path);

  std::vector<Device> devices;
  bool has_bluetooth_chip = false;
  for (const CuttlefishConfig::InstanceSpecific& inst : config.Instances()) {
    Device device(inst.adb_ip_and_port());
    // Add bluetooth chip if enabled
    if (inst.has_bluetooth() && !inst.enable_host_bluetooth_connector()) {
      Chip chip("BLUETOOTH");
      chip.fd_in = CF_EXPECT(MakeFifo(inst, "bt_fifo_vm.in"));
      chip.fd_out = CF_EXPECT(MakeFifo(inst, "bt_fifo_vm.out"));
      device.chips.emplace_back(std::move(chip));
      has_bluetooth_chip = true;
    }
    // Add uwb chip if enabled
    if (config.enable_host_uwb() && !inst.enable_host_uwb_connector()) {
      Chip chip("UWB");
      chip.fd_in = CF_EXPECT(MakeFifo(inst, "uwb_fifo_vm.in"));
      chip.fd_out = CF_EXPECT(MakeFifo(inst, "uwb_fifo_vm.out"));
      device.chips.emplace_back(std::move(chip));
    }
    // Add nfc chip if enabled
    if (EnableNetsimNfc(config)) {
      Chip chip("NFC");
      chip.fd_in = CF_EXPECT(MakeFifo(inst, "nfc_fifo_vm.in"));
      chip.fd_out = CF_EXPECT(MakeFifo(inst, "nfc_fifo_vm.out"));
      device.chips.emplace_back(std::move(chip));
    }
    // Add modem chip if enabled
    if (inst.enable_modem_netsim()) {
      // modem_count is the number of modems configured for this VM instance
      const int modem_count = inst.modem_simulator_instance_number();
      CF_EXPECT(modem_count >= 0 && modem_count < 4,
                "Modem simulator instance number should range between 0 and 3");
      const std::vector<std::string> port_strings =
          absl::StrSplit(inst.modem_simulator_ports(), ",");
      for (size_t i = 0;
           i < static_cast<size_t>(modem_count) && i < port_strings.size();
           ++i) {
        int port = 0;
        CF_EXPECT(absl::SimpleAtoi(port_strings[i], &port),
                  "Failed to parse modem simulator port: " << port_strings[i]);

        Fd vsock = CF_EXPECT(
            Fd::VsockServer(port, SOCK_STREAM,
                            inst.vhost_user_vsock()
                                ? std::make_optional(inst.vsock_guest_cid())
                                : std::nullopt),
            " (try `cvd reset`, or `pkill "
            "run_cvd` and `pkill crosvm`)");

        Chip chip("CELLULAR");
        chip.vsock_fd = std::move(vsock);
        chip.sim_type = inst.modem_simulator_sim_type();
        device.chips.emplace_back(std::move(chip));
      }
    }
    devices.emplace_back(std::move(device));
  }

  Command netsimd(NetsimdBinary());
  netsimd.AddParameter("-s");
  AddDevicesParameter(netsimd, devices);
  // Release SharedFDs, they've been duped by Command
  devices.clear();
  // Port configuration. Only take over rootcanal's HCI port when netsim
  // emulates Bluetooth, otherwise rootcanal may be listening on it.
  if (has_bluetooth_chip) {
    netsimd.AddParameter("--hci_port=", config.rootcanal_hci_port());
  }

  if (EnableNetsimNfc(config)) {
    netsimd.AddParameter("--grpc_uds_path=",
                         grpc_socket.CreateGrpcSocket("NetsimControlServer"));
    if (ShouldPassCasimirRfPath(config, instance)) {
      netsimd.AddParameter("--casimir_rf_path=",
                           environment.casimir_rf_socket_path());
    }
  }

  // When no connector is requested, add the instance number
  if (IsPrimaryNetsim(config)) {
    // external instance numbers start at 1 not 0
    netsimd.AddParameter("--instance_num=", config.netsim_instance_num() + 1);
  } else {
    // If instance_num is not the target, then inform netsim to forward
    // packets to another netsim daemon that was launched from cuttlefish with
    // a different instance_num.
    netsimd.AddParameter("--connector_instance_num=",
                         config.netsim_connector_instance_num() + 1);
  }

  // Add parameters from passthrough option --netsim-args.
  for (const std::string& arg : config.netsim_args()) {
    netsimd.AddParameter(arg);
  }

  // Add command for forwarding the HCI port to a vsock server.
  Command hci_vsock_proxy(SocketVsockProxyBinary());
  hci_vsock_proxy.AddParameter("--server_type=vsock");
  hci_vsock_proxy.AddParameter("--server_vsock_port=",
                               config.rootcanal_hci_port());
  hci_vsock_proxy.AddParameter("--server_vsock_id=",
                               instance.vsock_guest_cid());
  hci_vsock_proxy.AddParameter("--client_type=tcp");
  hci_vsock_proxy.AddParameter("--client_tcp_host=127.0.0.1");
  hci_vsock_proxy.AddParameter("--client_tcp_port=",
                               config.rootcanal_hci_port());
  if (instance.vhost_user_vsock()) {
    hci_vsock_proxy.AddParameter("--vhost_user_vsock=true");
  }

  // Add command for forwarding the test port to a vsock server.
  Command test_vsock_proxy(SocketVsockProxyBinary());
  test_vsock_proxy.AddParameter("--server_type=vsock");
  test_vsock_proxy.AddParameter("--server_vsock_port=",
                                config.rootcanal_test_port());
  test_vsock_proxy.AddParameter("--server_vsock_id=",
                                instance.vsock_guest_cid());
  test_vsock_proxy.AddParameter("--client_type=tcp");
  test_vsock_proxy.AddParameter("--client_tcp_host=127.0.0.1");
  test_vsock_proxy.AddParameter("--client_tcp_port=",
                                config.rootcanal_test_port());
  if (instance.vhost_user_vsock()) {
    test_vsock_proxy.AddParameter("--vhost_user_vsock=true");
  }

  commands.emplace_back(std::move(netsimd));
  commands.emplace_back(std::move(hci_vsock_proxy));
  commands.emplace_back(std::move(test_vsock_proxy));
  return commands;
}

}  // namespace cuttlefish
