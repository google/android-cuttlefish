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

#include "cuttlefish/host/commands/run_cvd/launch/open_wrt.h"

#include <optional>
#include <string>
#include <vector>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/host/commands/run_cvd/launch/cvdalloc.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/open_wrt_vm.h"
#include "cuttlefish/host/commands/run_cvd/launch/wmediumd_server.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/openwrt_args.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/crosvm_builder.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::vector<MonitorCommand>> OpenWrtCommands(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    WmediumdServer& wmediumd_server, Cvdalloc& cvdalloc) {
  if (instance.ap_boot_flow() == APBootFlow::None ||
      !VmManagerIsCrosvm(config)) {
    return {};
  }

  static constexpr int kOpenwrtVmResetExitCode = 32;
  static constexpr char kCrosvmForApSocket[] = "ap_control.sock";

  // TODO(b/305102099): Due to hostapd issue of OpenWRT 22.03.X versions,
  // OpenWRT instance should be rebooted.
  VLOG(0) << "Restart OpenWRT due to hostapd issue";

  const OpenWrtVmOptions options = {
      .snapshot_suffix = "_openwrt",
      .reset_exit_code = kOpenwrtVmResetExitCode,
      .control_socket_name = kCrosvmForApSocket,
      .overlay_disk_name = "ap_overlay.img",
      .boot_log_name = kLogNameCrosvmOpenWrtBoot,
      .console_log_name = kLogNameCrosvmOpenWrt,
      .log_tee_name = "openwrt",
      .configure_vm = [&](CrosvmBuilder& ap_cmd) -> Result<void> {
        ap_cmd.Cmd().AddPrerequisite(
            [&cvdalloc, &wmediumd_server]() -> Result<void> {
              if (cvdalloc.Enabled()) {
                CF_EXPECT(cvdalloc.WaitForAvailability());
                LOG(INFO) << "openwrt (run_cvd): cvdalloc is available.";
              }
              CF_EXPECT(wmediumd_server.WaitForAvailability());
              return {};
            });

        if (!environment.vhost_user_mac80211_hwsim().empty()) {
          ap_cmd.AddVhostUser("mac80211-hwsim",
                              environment.vhost_user_mac80211_hwsim());
        }
        if (environment.enable_wifi() && instance.enable_tap_devices() &&
            !InSandbox()) {
          ap_cmd.AddTap(instance.wifi_tap_name(), /*mac=*/std::nullopt,
                        /*pci=*/std::nullopt, instance.vhost_net());
        }

        const auto openwrt_args = OpenwrtArgsFromConfig(instance);
        switch (instance.ap_boot_flow()) {
          case APBootFlow::Grub:
            if (VmManagerIsQemu(config)) {
              ap_cmd.AddReadWriteDisk(
                  instance.persistent_ap_composite_overlay_path());
            } else {
              ap_cmd.AddReadWriteDisk(
                  instance.persistent_ap_composite_disk_path());
            }
            ap_cmd.Cmd().AddParameter("--bios=", instance.bootloader());
            break;
          case APBootFlow::LegacyDirect:
            ap_cmd.Cmd().AddParameter("--params=\"root=/dev/vda1\"");
            for (const auto& openwrt_arg : openwrt_args) {
              ap_cmd.Cmd().AddParameter("--params=" + openwrt_arg.first + "=" +
                                        openwrt_arg.second);
            }
            ap_cmd.Cmd().AddParameter(config.ap_kernel_image());
            break;
          default:
            break;
        }
        return {};
      },
  };
  return BuildOpenWrtCrosvmVm(config, instance, log_tee, options);
}

}  // namespace cuttlefish
