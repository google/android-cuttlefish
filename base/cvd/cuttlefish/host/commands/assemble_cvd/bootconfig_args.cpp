/*
 * Copyright (C) 2021 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/bootconfig_args.h"

#include <stdint.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/guest_renderengine_backend.h"
#include "cuttlefish/host/libs/config/secure_hals.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/vm_manager/create_vm_manager.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

namespace {

static constexpr absl::string_view kLegacyBoardBootconfigKeysShared[] = {
    // clang-format off
    "androidboot.display_device",
    "androidboot.hardware",
    "androidboot.vendor.apex.com.android.wifi.hal",
    "androidboot.vendor.apex.com.google.emulated.camera.provider.hal",
    "kernel.mac80211_hwsim.radios",
    "kernel.vmw_vsock_virtio_transport_common.virtio_transport_max_vsock_pkt_buf_size",
    // clang-format on
};

static constexpr absl::string_view kLegacyBoardBootconfigKeysAuto[] = {
    "androidboot.cuttlefish_service_bluetooth_checker",
    "androidboot.hibernation_resume_device",

    // Used by `sdv_ivi_cf` targets.
    "androidboot.sdv.rpc.interface",
    "androidboot.sdv.telemetry.enabled",
};

static constexpr absl::string_view kLegacyBoardBootconfigKeysMinidroid[] = {
    "androidboot.adb.enabled",
    "androidboot.init_rc",
    "androidboot.microdroid.debuggable",
};

static constexpr absl::string_view kLegacyBoardBootconfigKeysSdvCore[] = {
    "androidboot.adb.enabled",
    "androidboot.init_rc",
    "androidboot.microdroid.debuggable",
    "androidboot.sdv.health_monitor.agent_startup_timeout_sec",
    "androidboot.sdv.max_bundles_management_threads",
    "androidboot.sdv.oem_metadata_device",
    "androidboot.sdv.oem_slot_a_device",
    "androidboot.sdv.oem_slot_b_device",
    "androidboot.sdv.rpc.interface",
    "androidboot.sdv.telemetry.enabled",
    "androidboot.sdv.telemetry.enabled:",
};

static constexpr absl::string_view kLegacyBoardBootconfigKeysDesktop[] = {
    "androidboot.vendor.apex.com.android.hardware.radio.desktop",
};

template <typename T>
void AppendMapWithReplacement(T* destination, const T& source) {
  for (const auto& [k, v] : source) {
    (*destination)[k] = v;
  }
}

Result<std::unordered_map<std::string, std::string>> ConsoleBootconfig(
    const CuttlefishConfig::InstanceSpecific& instance) {
  std::unordered_map<std::string, std::string> bootconfig_args;
  if (instance.console()) {
    bootconfig_args["androidboot.console"] = instance.console_dev();
    bootconfig_args["androidboot.serialconsole"] = "1";
  } else {
    // Specify an invalid path under /dev, so the init process will disable the
    // console service due to the console not being found. On physical devices,
    // *and on older kernels* it is enough to not specify androidboot.console=
    // *and* not specify the console= kernel command line parameter, because
    // the console and kernel dmesg are muxed. However, on cuttlefish, we don't
    // need to mux, and would prefer to retain the kernel dmesg logging, so we
    // must work around init falling back to the check for /dev/console (which
    // we'll always have).
    // bootconfig_args["androidboot.console"] = "invalid";
    // The bug above has been fixed in Android 14 and later so we can just
    // specify androidboot.serialconsole=0 instead.
    bootconfig_args["androidboot.serialconsole"] = "0";
  }
  return bootconfig_args;
}

}  // namespace

// Bootconfing args should be added to the launcher and no longer via the build
// system variable `BOARD_BOOTCONFIG`. Allow legacy keys for backward
// compatibility.
Result<void> ValidateBoardBootconfigKeys(
    const cuttlefish::DeviceType type,
    const std::map<std::string, std::string, std::less<void>> args) {
  std::unordered_set<std::string> used_args;
  used_args.reserve(args.size());
  for (const auto& [arg, unused_arg_value] : args) {
    used_args.insert(arg);
  }

  std::unordered_set<std::string> allowed_args(
      std::begin(kLegacyBoardBootconfigKeysShared),
      std::end(kLegacyBoardBootconfigKeysShared));
  if (type == cuttlefish::DeviceType::Auto) {
    allowed_args.insert(std::begin(kLegacyBoardBootconfigKeysAuto),
                        std::end(kLegacyBoardBootconfigKeysAuto));
  } else if (type == cuttlefish::DeviceType::Minidroid) {
    allowed_args.insert(std::begin(kLegacyBoardBootconfigKeysMinidroid),
                        std::end(kLegacyBoardBootconfigKeysMinidroid));
  } else if (type == cuttlefish::DeviceType::Desktop) {
    allowed_args.insert(std::begin(kLegacyBoardBootconfigKeysDesktop),
                        std::end(kLegacyBoardBootconfigKeysDesktop));
  } else if (type == cuttlefish::DeviceType::Unknown) {
    // Sdv core targets don't define device type yet.
    allowed_args.insert(std::begin(kLegacyBoardBootconfigKeysSdvCore),
                        std::end(kLegacyBoardBootconfigKeysSdvCore));
  }

  for (const std::string& arg : allowed_args) {
    used_args.erase(arg);
  }

  CF_EXPECTF(used_args.empty(),
             "Error: detected new `BOARD_BOOTCONFIG` key(s): \"{}\" for device "
             "type: \"{}\"!!! Please "
             "add new bootconfig args to the `cvd` launcher.",
             absl::StrJoin(used_args, "\", \""), static_cast<int>(type));

  return {};
}

Result<std::unordered_map<std::string, std::string>> BootconfigArgsFromConfig(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const std::map<std::string, std::string, std::less<void>>
        builtin_bootconfig_args) {
  CF_EXPECT(ValidateBoardBootconfigKeys(instance.device_type(),
                                        builtin_bootconfig_args));

  std::unordered_map<std::string, std::string> bootconfig_args;

  AppendMapWithReplacement(&bootconfig_args,
                           CF_EXPECT(ConsoleBootconfig(instance)));

  auto vmm =
      vm_manager::GetVmManager(config.vm_manager(), instance.target_arch());
  CF_EXPECTF(vmm != nullptr, "Invalid or unsupported VM manager: {}",
             config.vm_manager());
  AppendMapWithReplacement(&bootconfig_args,
                           CF_EXPECT(vmm->ConfigureBootDevices(instance)));

  AppendMapWithReplacement(&bootconfig_args,
                           CF_EXPECT(vmm->ConfigureGraphics(instance)));

  bootconfig_args["androidboot.serialno"] = instance.serial_number();
  bootconfig_args["androidboot.ddr_size"] =
      std::to_string(instance.ddr_mem_mb()) + "MB";

  // TODO(b/131884992): update to specify multiple once supported.
  const auto display_configs = instance.display_configs();
  if (!display_configs.empty()) {
    bootconfig_args["androidboot.lcd_density"] =
        std::to_string(display_configs[0].dpi);
  }

  bootconfig_args["androidboot.setupwizard_mode"] = instance.setupwizard_mode();

  bootconfig_args["androidboot.enable_bootanimation"] =
      std::to_string(instance.enable_bootanimation());

  if (!instance.guest_enforce_security()) {
    bootconfig_args["androidboot.selinux"] = "permissive";
  }

  if (instance.tombstone_receiver_port()) {
    bootconfig_args["androidboot.vsock_tombstone_port"] =
        std::to_string(instance.tombstone_receiver_port());
  }

  if (instance.openthread_node_id()) {
    bootconfig_args["androidboot.openthread_node_id"] =
        std::to_string(instance.openthread_node_id());
  }

  // The host no longer implements confirmation UI. Guests that still ship the
  // ConfirmationUI HAL only start it when this property is set, and report
  // UNIMPLEMENTED when it is not "1".
  // TODO: b/430308370 - Remove once the guest HAL is gone.
  bootconfig_args["androidboot.enable_confirmationui"] = "0";

  if (instance.audiocontrol_server_port()) {
    bootconfig_args["androidboot.vendor.audiocontrol.server.cid"] =
        std::to_string(instance.vsock_guest_cid());
    bootconfig_args["androidboot.vendor.audiocontrol.server.port"] =
        std::to_string(instance.audiocontrol_server_port());
    if (instance.enable_car_audiocontrol_proxy()) {
      bootconfig_args["androidboot.vendor.audiocontrol.server.enabled"] =
          "true";
    }
  }

  if (!instance.enable_audio()) {
    bootconfig_args["androidboot.audio.tinyalsa.ignore_output"] = "true";
    bootconfig_args["androidboot.audio.tinyalsa.simulate_input"] = "true";
  }

  if (instance.camera_server_port()) {
    bootconfig_args["androidboot.vsock_camera_port"] =
        std::to_string(instance.camera_server_port());
    bootconfig_args["androidboot.vsock_camera_cid"] =
        std::to_string(instance.vsock_guest_cid());
  }

  if (instance.lights_server_port()) {
    bootconfig_args["androidboot.vsock_lights_port"] =
        std::to_string(instance.lights_server_port());
    bootconfig_args["androidboot.vsock_lights_cid"] =
        std::to_string(instance.vsock_guest_cid());
  }

  if (instance.virtual_tuner_server_port()) {
    bootconfig_args["androidboot.vsock_virtual_tuner_port"] =
        std::to_string(instance.virtual_tuner_server_port());
  }

  // Export modem simulator ports for both standalone modem_simulator and
  // netsim. The guest RIL (ag/40529282) polls ro.boot.modem_simulator_ports on
  // startup to connect over VSOCK regardless of which daemon handles the host
  // connection.
  if ((instance.enable_modem_simulator() || instance.enable_modem_netsim()) &&
      !instance.modem_simulator_ports().empty()) {
    bootconfig_args["androidboot.modem_simulator_ports"] =
        instance.modem_simulator_ports();
  }

  if (!instance.ril_ipaddr().empty()) {
    bootconfig_args["androidboot.ril_ipaddr"] = instance.ril_ipaddr();
  }
  if (!instance.ril_gateway().empty()) {
    bootconfig_args["androidboot.ril_gateway"] = instance.ril_gateway();
  }
  if (!instance.ril_dns().empty()) {
    bootconfig_args["androidboot.ril_dns"] = instance.ril_dns();
  }
  if (instance.ril_prefixlen() > 0) {
    bootconfig_args["androidboot.ril_prefixlen"] =
        std::to_string(instance.ril_prefixlen());
  }

  // Once all Cuttlefish kernel versions are at least 5.15, filename encryption
  // will not need to be set conditionally. HCTR2 will always be available.
  // At that point fstab.cf.f2fs.cts and fstab.cf.ext4.cts can be removed.
  std::string fstab_suffix = fmt::format("cf.{}.{}", instance.userdata_format(),
                                         instance.filename_encryption_mode());

  bootconfig_args["androidboot.fstab_suffix"] = fstab_suffix;

  bootconfig_args["androidboot.wifi_mac_prefix"] =
      std::to_string(instance.wifi_mac_prefix());

  // Non-native architecture implies a significantly slower execution speed, so
  // set a large timeout multiplier.
  if (!IsHostCompatible(instance.target_arch())) {
    bootconfig_args["androidboot.hw_timeout_multiplier"] = "50";
  } else {
    // Even on native architecture, Cuttlefish is still slower than physical
    // devices in CI environments, so add a small timeout multiplier.
    bootconfig_args["androidboot.hw_timeout_multiplier"] = "3";
  }

  // TODO(b/217564326): improve this checks for a hypervisor in the VM.
  switch (instance.target_arch()) {
    case Arch::Arm64:
      // The guest bootloader reports the hypervisor properties.
      break;
    case Arch::X86:
    case Arch::X86_64:
      bootconfig_args["androidboot.hypervisor.version"] =
          "cf-" + ToString(config.vm_manager());
      bootconfig_args["androidboot.hypervisor.vm.supported"] = "1";
      bootconfig_args["androidboot.hypervisor.protected_vm.supported"] = "0";
      break;
    case Arch::Arm:
    case Arch::RiscV64:
      bootconfig_args["androidboot.hypervisor.vm.supported"] = "0";
      bootconfig_args["androidboot.hypervisor.protected_vm.supported"] = "0";
      break;
  }
  if (!instance.kernel_path().empty()) {
    bootconfig_args["androidboot.kernel_hotswapped"] = "1";
  }
  if (!instance.initramfs_path().empty()) {
    bootconfig_args["androidboot.ramdisk_hotswapped"] = "1";
  }

  const auto& secure_hals = CF_EXPECT(config.secure_hals());
  if (secure_hals.count(SecureHal::kGuestKeymintNone)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.keymint"] =
        "none";
  } else if (secure_hals.count(SecureHal::kGuestKeymintInsecure)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.keymint"] =
        "com.android.hardware.keymint.rust_nonsecure";
  } else if (secure_hals.count(SecureHal::kGuestKeymintTrustyInsecure)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.keymint"] =
        "com.android.hardware.keymint.rust_cf_guest_trusty_nonsecure";
  } else {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.keymint"] =
        "com.android.hardware.keymint.rust_cf_remote";
  }

  // Preemptive for when we set up the HAL to be runtime selectable
  if (secure_hals.count(SecureHal::kGuestGatekeeperNone)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.gatekeeper"] =
        "none";
  } else if (secure_hals.count(SecureHal::kGuestGatekeeperInsecure)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.gatekeeper"] =
        "com.android.hardware.gatekeeper.nonsecure";
  } else {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.gatekeeper"] =
        "com.android.hardware.gatekeeper.cf_remote";
  }

  // jcardsimulator
  if (secure_hals.count(SecureHal::kGuestStrongboxInsecure)) {
    bootconfig_args
        ["androidboot.vendor.apex.com.android.hardware.secure_element"] =
            "com.android.hardware.secure_element_jcardsim";
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.strongbox"] =
        "com.android.hardware.strongbox";
  } else {
    bootconfig_args
        ["androidboot.vendor.apex.com.android.hardware.secure_element"] =
            "com.android.hardware.secure_element";
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.strongbox"] =
        "none";
  }

  // Weaver HAL
  if (secure_hals.count(SecureHal::kGuestStrongboxInsecure)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.weaver"] =
        "com.android.hardware.weaver.ready_se";
  } else if (secure_hals.count(SecureHal::kHostWeaverSecure)) {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.weaver"] =
        "com.android.hardware.weaver.cf";
  } else {
    bootconfig_args["androidboot.vendor.apex.com.android.hardware.weaver"] =
        "none";
  }

  bootconfig_args
      ["androidboot.vendor.apex.com.android.hardware.graphics.composer"] =
          instance.hwcomposer() == kHwComposerDrm
              ? "com.android.hardware.graphics.composer.drm_hwcomposer"
              : "com.android.hardware.graphics.composer.ranchu";

  const GpuMode gpu_mode = instance.gpu_mode();
  if (gpu_mode != GpuMode::None) {
    if (IsGfxstreamMode(gpu_mode)) {
      if (instance.has_vulkan_gfxstream_apex()) {
        bootconfig_args["androidboot.vendor.apex.com.google.cf.vulkan"] =
            "com.google.cf.vulkan.gfxstream";
      }
    } else if (gpu_mode == GpuMode::GuestLavapipe) {
      if (instance.has_vulkan_lavapipe_apex()) {
        bootconfig_args["androidboot.vendor.apex.com.google.cf.vulkan"] =
            "com.google.cf.vulkan.lavapipe";
      }
    } else if (gpu_mode == GpuMode::GuestSwiftshader) {
      if (instance.has_vulkan_swiftshader_apex()) {
        bootconfig_args["androidboot.vendor.apex.com.google.cf.vulkan"] =
            "com.google.cf.vulkan.swiftshader";
      }
    } else if (gpu_mode == GpuMode::Venus) {
      if (instance.has_vulkan_venus_apex()) {
        bootconfig_args["androidboot.vendor.apex.com.google.cf.vulkan"] =
            "com.google.cf.vulkan.venus";
      }
    }
  }

  if (const GuestRenderEngineBackend backend =
          instance.guest_renderengine_backend();
      backend != GuestRenderEngineBackend::kUnknown) {
    bootconfig_args["androidboot.hardware.guest_renderengine_backend"] =
        ToString(backend);
  }

  if (instance.vhal_proxy_server_port()) {
    bootconfig_args["androidboot.vhal_proxy_server_port"] =
        std::to_string(instance.vhal_proxy_server_port());
    int32_t instance_id;
    CF_EXPECTF(absl::SimpleAtoi(instance.id(), &instance_id),
               "instance id: {} is not a valid int", instance.id());
    // The static ethernet IP address assigned for the guest.
    bootconfig_args["androidboot.auto_eth_guest_addr"] =
        fmt::format("192.168.98.{}", instance_id + 2);
  }

  if (config.virtio_mac80211_hwsim()) {
    bootconfig_args["androidboot.wifi_impl"] = "mac80211_hwsim_virtio";
  } else {
    bootconfig_args["androidboot.wifi_impl"] = "virt_wifi";
  }

  const config::MultiportConsoles multiport_consoles =
      instance.multiport_consoles();
  if (instance.has_bluetooth() && !multiport_consoles.bluetooth().empty()) {
    bootconfig_args["androidboot.virtio_console_multiport.bluetooth"] = "1";
  }
  if (config.enable_host_uwb() && !multiport_consoles.uwb().empty()) {
    bootconfig_args["androidboot.virtio_console_multiport.uwb"] = "1";
  }
  if (config.enable_host_nfc() && !multiport_consoles.nfc().empty()) {
    bootconfig_args["androidboot.virtio_console_multiport.nfc"] = "1";
  }

  if (!builtin_bootconfig_args.count(
          "androidboot.vendor.apex.com.google.emulated.camera.provider.hal")) {
    bootconfig_args
        ["androidboot.vendor.apex.com.google.emulated.camera.provider.hal"] =
            // Camera configs is only populated for virtio-media host camera
            // devices. The V4L2 Camera HAL implementation would handle all
            // (possibly multiple) host cameras devices.
        instance.media_configs().empty()
            ? "com.google.emulated.camera.provider.hal"
            : "com.google.emulated.camera.provider.hal.v4l2";
  }

  constexpr char kBluetoothChecker[] =
      "androidboot.cuttlefish_service_bluetooth_checker";
  const bool bt_check_configured =
      builtin_bootconfig_args.count(kBluetoothChecker) > 0;
  // # TODO (b/405655265) Remove once the BT issue is fixed
  const bool device_is_auto =
      instance.device_type() == cuttlefish::DeviceType::Auto;
  const bool bt_check_needed = !device_is_auto && instance.has_bluetooth();
  if (!bt_check_needed && !bt_check_configured) {
    bootconfig_args[kBluetoothChecker] = "false";
  }

  if (!instance.vcpu_config_path().empty()) {
    auto vcpu_config_json =
        CF_EXPECT(LoadFromFile(instance.vcpu_config_path()));

    const auto guest_soc =
        CF_EXPECT(GetValue<std::string>(vcpu_config_json, {"guest_soc"}));

    bootconfig_args["androidboot.guest_soc.model"] = guest_soc;
  }

  std::vector<std::string> args = instance.extra_bootconfig_args();

  VLOG(0) << "Parsing extra_bootconfig_args of size:" << args.size()
          << "; Contents: " << absl::StrJoin(args, "\n");

  for (const std::string& kv : args) {
    if (kv.empty()) {
      continue;
    }
    const std::vector<absl::string_view> parts = absl::StrSplit(kv, '=');
    CF_EXPECT_EQ(parts.size(), 2,
                 "Failed to parse --extra_bootconfig_args: \"" << kv << "\"");
    bootconfig_args.insert_or_assign(std::string(parts[0]),
                                     std::string(parts[1]));
  }

  return bootconfig_args;
}

Result<std::string> BootconfigArgsString(
    const std::unordered_map<std::string, std::string>& args,
    const std::string& separator) {
  std::vector<std::string> combined_args;
  for (const auto& [k, v] : args) {
    CF_EXPECTF(!v.empty(), "Found empty bootconfig value for {}", k);
    combined_args.push_back(k + "=" + v);
  }
  return absl::StrJoin(combined_args, separator);
}

}  // namespace cuttlefish
