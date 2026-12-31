//
// Copyright (C) 2019 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/secure_env.h"

#include <string>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/files/create_or_reuse_and_drain_fifo.h"
#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"
#include "cuttlefish/host/commands/run_cvd/launch/snapshot_control_files.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/config/secure_hals.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<MonitorCommand> SecureEnv(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const SnapshotControlFiles& snapshot_control_files,
    KernelLogMonitor& kernel_log_monitor) {
  Command command(SecureEnvBinary());
  // Nothing serves confirmation UI anymore, but secure_env from Android builds
  // is not substituted from the host package and still CHECK-fails without
  // this socket.
  command.AddParameter("-confui_server_fd=",
                       snapshot_control_files.confui_server_fd);
  command.AddParameter("-snapshot_control_fd=",
                       snapshot_control_files.secure_env_snapshot_control_fd);
  // Weaver and Strongbox/JCardSimulator flags are not understood by older
  // Android images.
  command.AddParameter(
      "--undefok=jcardsim_fd_out,jcardsim_fd_in,weaver_fd_out,weaver_fd_in,"
      "weaver_storage_path,enable_jcard_simulator,jcardsim_storage_dir");

  std::vector<std::string> fifo_paths = {
      instance.PerInstanceInternalPath("keymaster_fifo_vm.in"),
      instance.PerInstanceInternalPath("keymaster_fifo_vm.out"),
      instance.PerInstanceInternalPath("gatekeeper_fifo_vm.in"),
      instance.PerInstanceInternalPath("gatekeeper_fifo_vm.out"),
      instance.PerInstanceInternalPath("oemlock_fifo_vm.in"),
      instance.PerInstanceInternalPath("oemlock_fifo_vm.out"),
      instance.PerInstanceInternalPath("keymint_fifo_vm.in"),
      instance.PerInstanceInternalPath("keymint_fifo_vm.out"),
      instance.PerInstanceInternalPath("jcardsim_fifo_vm.in"),
      instance.PerInstanceInternalPath("jcardsim_fifo_vm.out"),
      instance.PerInstanceInternalPath("weaver_fifo_vm.in"),
      instance.PerInstanceInternalPath("weaver_fifo_vm.out"),
  };
  std::vector<SharedFD> fifos;
  for (const auto& path : fifo_paths) {
    fifos.emplace_back(CF_EXPECT(CreateOrReuseAndDrainFifo(path, 0660)));
  }
  command.AddParameter("-keymaster_fd_out=", fifos[0]);
  command.AddParameter("-keymaster_fd_in=", fifos[1]);
  command.AddParameter("-gatekeeper_fd_out=", fifos[2]);
  command.AddParameter("-gatekeeper_fd_in=", fifos[3]);
  command.AddParameter("-oemlock_fd_out=", fifos[4]);
  command.AddParameter("-oemlock_fd_in=", fifos[5]);
  command.AddParameter("-keymint_fd_out=", fifos[6]);
  command.AddParameter("-keymint_fd_in=", fifos[7]);
  command.AddParameter("-jcardsim_fd_out=", fifos[8]);
  command.AddParameter("-jcardsim_fd_in=", fifos[9]);
  command.AddParameter("-weaver_fd_out=", fifos[10]);
  command.AddParameter("-weaver_fd_in=", fifos[11]);
  command.AddParameter("-weaver_storage_path=",
                       instance.PerInstanceInternalPath("weaver_storage.json"));

  const auto& secure_hals = CF_EXPECT(config.secure_hals());
  bool secure_keymint = secure_hals.count(SecureHal::kHostKeymintSecure) > 0;
  command.AddParameter("-keymint_impl=", secure_keymint ? "tpm" : "software");
  bool secure_gatekeeper =
      secure_hals.count(SecureHal::kHostGatekeeperSecure) > 0;
  auto gatekeeper_impl = secure_gatekeeper ? "tpm" : "software";
  command.AddParameter("-gatekeeper_impl=", gatekeeper_impl);

  bool secure_oemlock = secure_hals.count(SecureHal::kHostOemlockSecure) > 0;
  auto oemlock_impl = secure_oemlock ? "tpm" : "software";
  command.AddParameter("-oemlock_impl=", oemlock_impl);

  command.AddParameter("-kernel_events_fd=",
                       CF_EXPECT(kernel_log_monitor.CreateSubscriberPipe()));

  bool enable_jcard_simulator =
      secure_hals.count(SecureHal::kGuestStrongboxInsecure) > 0;
  command.AddParameter("--enable_jcard_simulator=", enable_jcard_simulator);
  command.AddParameter("-jcardsim_storage_dir=",
                       instance.PerInstanceInternalPath("jcardsim_state"));

  return command;
}

}  // namespace cuttlefish
