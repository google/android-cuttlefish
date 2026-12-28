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

#include "cuttlefish/host/commands/run_cvd/launch/open_wrt_vm.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"

#include "cuttlefish/common/libs/utils/wait_for_unix_socket.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/vhost_device_rtc.h"
#include "cuttlefish/host/libs/command_util/snapshot_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/crosvm_builder.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::vector<MonitorCommand>> BuildOpenWrtCrosvmVm(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    const OpenWrtVmOptions& options) {
  std::vector<MonitorCommand> commands;
  CrosvmBuilder vm_cmd;

  const std::string first_time_argument = CF_EXPECT(
      GuestSnapshotRestoreArg(config, instance, options.snapshot_suffix));
  vm_cmd.ApplyProcessRestarter(instance.crosvm_binary(), first_time_argument,
                               options.reset_exit_code);
  vm_cmd.Cmd().AddParameter("run");
  vm_cmd.AddControlSocket(
      instance.PerInstanceInternalUdsPath(options.control_socket_name),
      instance.crosvm_binary());

  if (instance.enable_sandbox()) {
    vm_cmd.Cmd().AddParameter("--seccomp-policy-dir=",
                              instance.seccomp_policy_dir());
  } else {
    vm_cmd.Cmd().AddParameter("--disable-sandbox");
  }

  vm_cmd.AddReadWriteDisk(instance.PerInstancePath(options.overlay_disk_name));
  vm_cmd.AddSerialConsoleReadOnly(
      instance.PerInstanceLogPath(options.boot_log_name));
  vm_cmd.AddHvcReadOnly(instance.PerInstanceLogPath(options.console_log_name));

  if (options.configure_vm) {
    CF_EXPECT(options.configure_vm(vm_cmd));
  }

  bool use_vhost_user_rtc = false;
  std::string rtc_socket_path;
#ifdef __linux__
  if (instance.vhost_user_rtc()) {
    use_vhost_user_rtc = true;
    rtc_socket_path = VhostUserRtcSocketPath(instance, options.snapshot_suffix);
    std::vector<MonitorCommand> rtc_commands =
        CF_EXPECT(BuildVhostDeviceRtcCommands(
            log_tee, instance, rtc_socket_path,
            absl::StrCat("vhost_device_rtc", options.snapshot_suffix)));
    for (auto& cmd : rtc_commands) {
      commands.emplace_back(std::move(cmd));
    }
    vm_cmd.Cmd().AddPrerequisite([rtc_socket_path]() -> Result<void> {
      return WaitForUnixSocketListeningWithoutConnect(rtc_socket_path, 30);
    });
  }
#endif

  vm_cmd.AddCommonVmFlags({
      .kvm_path = config.kvm_path(),
      .use_balloon = instance.crosvm_use_balloon(),
      .use_rng = instance.crosvm_use_rng(),
      .enable_usb = false,
      .vhost_user_rtc = use_vhost_user_rtc,
      .vhost_user_rtc_socket = rtc_socket_path,
  });

  commands.emplace_back(CF_EXPECT(log_tee.CreateFullLogTee(
      vm_cmd.Cmd(), std::string(options.log_tee_name))));
  commands.emplace_back(std::move(vm_cmd.Cmd()));
  return commands;
}

}  // namespace cuttlefish
