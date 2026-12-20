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

#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/commands/run_cvd/launch/cvdalloc.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/wmediumd_server.h"
#include "cuttlefish/host/libs/command_util/snapshot_utils.h"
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
  std::vector<MonitorCommand> commands;
  if (instance.ap_boot_flow() == APBootFlow::None ||
      !VmManagerIsCrosvm(config)) {
    return commands;
  }

  static constexpr int kOpenwrtVmResetExitCode = 32;
  static constexpr char kCrosvmForApSocket[] = "ap_control.sock";

  CrosvmBuilder ap_cmd;

  ap_cmd.Cmd().AddPrerequisite([&cvdalloc, &wmediumd_server]() -> Result<void> {
    if (cvdalloc.Enabled()) {
      CF_EXPECT(cvdalloc.WaitForAvailability());
      LOG(INFO) << "openwrt (run_cvd): cvdalloc is available.";
    }
    CF_EXPECT(wmediumd_server.WaitForAvailability());
    return {};
  });

  std::string first_time_argument;
  if (IsRestoring(config)) {
    const std::string snapshot_dir_path = config.snapshot_path();
    const auto meta_info_json = CF_EXPECT(LoadMetaJson(snapshot_dir_path));
    const std::vector<std::string> selectors{kGuestSnapshotField,
                                             instance.id()};
    const std::string guest_snapshot_dir_suffix =
        CF_EXPECT(GetValue<std::string>(meta_info_json, selectors));
    // guest_snapshot_dir_suffix is relative to the snapshot_path
    const std::string restore_path = snapshot_dir_path + "/" +
                                     guest_snapshot_dir_suffix + "/" +
                                     kGuestSnapshotBase + "_openwrt";
    first_time_argument = "--restore=" + restore_path;
  }

  /* TODO(b/305102099): Due to hostapd issue of OpenWRT 22.03.X versions,
   * OpenWRT instance should be rebooted.
   */
  VLOG(0) << "Restart OpenWRT due to hostapd issue";
  ap_cmd.ApplyProcessRestarter(instance.crosvm_binary(), first_time_argument,
                               kOpenwrtVmResetExitCode);
  ap_cmd.Cmd().AddParameter("run");
  ap_cmd.AddControlSocket(
      instance.PerInstanceInternalUdsPath(kCrosvmForApSocket),
      instance.crosvm_binary());

  if (!config.kvm_path().empty()) {
    ap_cmd.AddKvmPath(config.kvm_path());
  }

  ap_cmd.Cmd().AddParameter("--no-usb");
  ap_cmd.Cmd().AddParameter("--core-scheduling=false");

  if (!environment.vhost_user_mac80211_hwsim().empty()) {
    ap_cmd.AddVhostUser("mac80211-hwsim",
                        environment.vhost_user_mac80211_hwsim());
  }
  if (environment.enable_wifi() && instance.enable_tap_devices() &&
      !InSandbox()) {
    ap_cmd.AddTap(instance.wifi_tap_name());
  }

  /* TODO(kwstephenkim): delete this code when Minidroid completely disables
   * the AP VM itself
   */
  if (!instance.crosvm_use_balloon()) {
    ap_cmd.Cmd().AddParameter("--no-balloon");
  }

  /* TODO(kwstephenkim): delete this code when Minidroid completely disables
   * the AP VM itself
   */
  if (!instance.crosvm_use_rng()) {
    ap_cmd.Cmd().AddParameter("--no-rng");
  }

  if (instance.enable_sandbox()) {
    ap_cmd.Cmd().AddParameter("--seccomp-policy-dir=",
                              instance.seccomp_policy_dir());
  } else {
    ap_cmd.Cmd().AddParameter("--disable-sandbox");
  }
  ap_cmd.AddReadWriteDisk(instance.PerInstancePath("ap_overlay.img"));

  const std::string boot_logs_path =
      instance.PerInstanceLogPath(kLogNameCrosvmOpenWrtBoot);
  const std::string logs_path =
      instance.PerInstanceLogPath(kLogNameCrosvmOpenWrt);
  ap_cmd.AddSerialConsoleReadOnly(boot_logs_path);
  ap_cmd.AddHvcReadOnly(logs_path);

  const auto openwrt_args = OpenwrtArgsFromConfig(instance);
  switch (instance.ap_boot_flow()) {
    case APBootFlow::Grub:
      if (VmManagerIsQemu(config)) {
        ap_cmd.AddReadWriteDisk(
            instance.persistent_ap_composite_overlay_path());
      } else {
        ap_cmd.AddReadWriteDisk(instance.persistent_ap_composite_disk_path());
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
      // must not be happened
      break;
  }

  commands.emplace_back(
      CF_EXPECT(log_tee.CreateFullLogTee(ap_cmd.Cmd(), "openwrt")));
  commands.emplace_back(std::move(ap_cmd.Cmd()));
  return commands;
}

}  // namespace cuttlefish
