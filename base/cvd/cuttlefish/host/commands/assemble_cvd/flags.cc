/*
 * Copyright (C) 2017 The Android Open Source Project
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
#include "cuttlefish/host/commands/assemble_cvd/flags.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#ifdef __linux__
#include <sys/socket.h>
#endif
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/utils/base64.h"
#include "cuttlefish/common/libs/utils/container.h"
#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/known_paths.h"
#include "cuttlefish/common/libs/utils/network.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/is_directory_empty.h"
#include "cuttlefish/host/commands/assemble_cvd/alloc.h"
#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/dice_handover.h"
#include "cuttlefish/host/commands/assemble_cvd/disk_image_flags_vectorization.h"
#include "cuttlefish/host/commands/assemble_cvd/display.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/android_efi_loader.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/blank_data_image_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/boot_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/bootloader.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/cpus.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/daemon.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/data_policy.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/display_proto.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/extra_kernel_cmdline.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/gpu_context_types.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/gpu_mode.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/guest_enforce_security.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/initramfs_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/kernel_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/mcu_config_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/parser.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/qemu_binary_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/restart_subprocesses.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/super_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/touchpad.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_cvdalloc.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/use_sdcard.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vendor_boot_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vhost_user_block.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vhost_user_rtc.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/graphics_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/commands/assemble_cvd/media.h"
#include "cuttlefish/host/commands/assemble_cvd/network_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/commands/assemble_cvd/system_image_dir_path_resolution.h"
#include "cuttlefish/host/commands/cvdalloc/interface.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/defaults/defaults.h"
#include "cuttlefish/host/libs/config/external_network_mode.h"
#include "cuttlefish/host/libs/config/fetcher_configs.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/host_tools_version.h"
#include "cuttlefish/host/libs/config/instance_nums.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/config/mte.h"
#include "cuttlefish/host/libs/config/secure_env_weaver.h"
#include "cuttlefish/host/libs/config/secure_hals.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/host/libs/vhal_proxy_server/vhal_proxy_server_eth_addr.h"
#include "cuttlefish/host/libs/vm_manager/create_vm_manager.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/io/native_filesystem.h"
#include "cuttlefish/posix/can_access.h"
#include "cuttlefish/result/result.h"

#define GET_FLAG_STR_VALUE(name)                                   \
  GetFlagStrValueForInstances(FLAGS_##name, instances_size, #name, \
                              name_to_default_value)
#define GET_FLAG_INT_VALUE(name)                                   \
  GetFlagIntValueForInstances(FLAGS_##name, instances_size, #name, \
                              name_to_default_value)
#define GET_FLAG_BOOL_VALUE(name)                                   \
  GetFlagBoolValueForInstances(FLAGS_##name, instances_size, #name, \
                               name_to_default_value)

namespace cuttlefish {

using vm_manager::GetVmManager;

namespace {

bool CanUseIsolatedKernelVsock() {
#ifdef __linux__
  static constexpr char kVsockNsModePath[] = "/proc/sys/net/vsock/ns_mode";
  const Result<std::string> contents = ReadFileContents(kVsockNsModePath);
  if (!contents.has_value() ||
      absl::StripAsciiWhitespace(*contents) != "local") {
    return false;
  }
  if (!CanAccess("/dev/vhost-vsock", R_OK | W_OK).has_value()) {
    return false;
  }
  const int sock = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (sock < 0) {
    return false;
  }
  close(sock);
  return true;
#else
  return false;
#endif
}

Result<std::pair<uint16_t, uint16_t>> ParsePortRange(const std::string& flag) {
  static const std::regex rgx("[0-9]+:[0-9]+");
  CF_EXPECTF(std::regex_match(flag, rgx),
             "Port range flag has invalid value: '{}'", flag);
  std::pair<uint16_t, uint16_t> port_range;
  std::stringstream ss(flag);
  char c;
  ss >> port_range.first;
  ss.read(&c, 1);
  ss >> port_range.second;
  return port_range;
}

std::string StrForInstance(const std::string& prefix, int num) {
  std::ostringstream stream;
  stream << prefix << std::setfill('0') << std::setw(2) << num;
  return stream.str();
}

Result<std::unordered_map<int, std::string>> CreateNumToWebrtcDeviceIdMap(
    const CuttlefishConfig& tmp_config_obj,
    const std::vector<int32_t>& instance_nums,
    const std::string& webrtc_device_id_flag) {
  std::unordered_map<int, std::string> output_map;
  if (webrtc_device_id_flag.empty()) {
    for (const auto num : instance_nums) {
      const auto const_instance = tmp_config_obj.ForInstance(num);
      output_map[num] = const_instance.instance_name();
    }
    return output_map;
  }
  std::vector<absl::string_view> tokens =
      absl::StrSplit(webrtc_device_id_flag, ',', absl::SkipEmpty());
  CF_EXPECTF(tokens.size() == 1 || tokens.size() == instance_nums.size(),
             "--webrtc_device_ids provided {} tokens while 1 or {} is "
             "expected.",
             tokens.size(), instance_nums.size());
  CF_EXPECT(!tokens.empty(), "--webrtc_device_ids is ill-formatted");

  std::vector<absl::string_view> device_ids;
  if (tokens.size() != instance_nums.size()) {
    /* this is only possible when tokens.size() == 1
     * and instance_nums.size() > 1. The token must include {num}
     * so that the token pattern can be expanded to multiple instances.
     */
    auto device_id = tokens.front();
    CF_EXPECT(device_id.find("{num}") != std::string::npos,
              "If one webrtc_device_ids is given for multiple instances, "
              "{num} should be included in webrtc_device_id.");
    device_ids =
        std::vector<absl::string_view>(instance_nums.size(), tokens.front());
  }

  if (tokens.size() == instance_nums.size()) {
    // doesn't have to include {num}
    device_ids = std::move(tokens);
  }

  auto itr = device_ids.begin();
  for (const auto num : instance_nums) {
    absl::string_view device_id_view(itr->data(), itr->size());
    output_map[num] =
        absl::StrReplaceAll(device_id_view, {{"{num}", std::to_string(num)}});
    ++itr;
  }
  return output_map;
}

/**
 * Returns a mapping between flag name and "gflags default_value" as strings for
 * flags defined in the binary.
 */
std::map<std::string, std::string> CurrentFlagsToDefaultValue() {
  std::map<std::string, std::string> name_to_default_value;
  std::vector<gflags::CommandLineFlagInfo> self_flags;
  gflags::GetAllFlags(&self_flags);
  for (auto& flag : self_flags) {
    name_to_default_value[flag.name] = flag.default_value;
  }
  return name_to_default_value;
}

Result<std::vector<bool>> GetFlagBoolValueForInstances(
    const std::string& flag_values, int32_t instances_size,
    const std::string& flag_name,
    const std::map<std::string, std::string>& name_to_default_value) {
  std::vector<absl::string_view> flag_vec = absl::StrSplit(flag_values, ",");
  std::vector<bool> value_vec(instances_size);

  auto default_value_it = name_to_default_value.find(flag_name);
  CF_EXPECT(default_value_it != name_to_default_value.end());
  std::vector<absl::string_view> default_value_vec =
      absl::StrSplit(default_value_it->second, ",");

  for (int instance_index = 0; instance_index < instances_size;
       instance_index++) {
    if (instance_index >= flag_vec.size()) {
      value_vec[instance_index] = value_vec[0];
    } else {
      if (flag_vec[instance_index] == "unset" ||
          flag_vec[instance_index] == "\"unset\"") {
        absl::string_view default_value = default_value_vec[0];
        if (instance_index < default_value_vec.size()) {
          default_value = default_value_vec[instance_index];
        }
        value_vec[instance_index] =
            CF_EXPECT(ParseBool(default_value, flag_name));
      } else {
        value_vec[instance_index] =
            CF_EXPECT(ParseBool(flag_vec[instance_index], flag_name));
      }
    }
  }
  return value_vec;
}

Result<std::vector<int>> GetFlagIntValueForInstances(
    const std::string& flag_values, int32_t instances_size,
    const std::string& flag_name,
    const std::map<std::string, std::string>& name_to_default_value) {
  std::vector<absl::string_view> flag_vec = absl::StrSplit(flag_values, ",");
  std::vector<int> value_vec(instances_size);

  auto default_value_it = name_to_default_value.find(flag_name);
  CF_EXPECT(default_value_it != name_to_default_value.end());
  std::vector<absl::string_view> default_value_vec =
      absl::StrSplit(default_value_it->second, ",");

  for (int instance_index = 0; instance_index < instances_size;
       instance_index++) {
    if (instance_index >= flag_vec.size()) {
      value_vec[instance_index] = value_vec[0];
    } else {
      if (flag_vec[instance_index] == "unset" ||
          flag_vec[instance_index] == "\"unset\"") {
        absl::string_view default_value = default_value_vec[0];
        if (instance_index < default_value_vec.size()) {
          default_value = default_value_vec[instance_index];
        }
        CF_EXPECTF(absl::SimpleAtoi(default_value, &value_vec[instance_index]),
                   "Failed to parse value '{}' for '{}'", default_value,
                   flag_name);
      } else {
        CF_EXPECTF(absl::SimpleAtoi(flag_vec[instance_index],
                                    &value_vec[instance_index]),
                   "Failed to parse value '{}' for '{}'",
                   flag_vec[instance_index], flag_name);
      }
    }
  }
  return value_vec;
}

Result<std::vector<std::string>> GetFlagStrValueForInstances(
    const std::string& flag_values, int32_t instances_size,
    const std::string& flag_name,
    const std::map<std::string, std::string>& name_to_default_value) {
  if (instances_size == 1) {
    return std::vector<std::string>{flag_values};
  }
  std::vector<absl::string_view> flag_vec = absl::StrSplit(flag_values, ",");
  std::vector<std::string> value_vec(instances_size);

  auto default_value_it = name_to_default_value.find(flag_name);
  CF_EXPECT(default_value_it != name_to_default_value.end());
  std::vector<absl::string_view> default_value_vec =
      absl::StrSplit(default_value_it->second, ",");

  for (int instance_index = 0; instance_index < instances_size;
       instance_index++) {
    if (instance_index >= flag_vec.size()) {
      value_vec[instance_index] = value_vec[0];
    } else {
      if (flag_vec[instance_index] == "unset" ||
          flag_vec[instance_index] == "\"unset\"") {
        absl::string_view default_value = default_value_vec[0];
        if (instance_index < default_value_vec.size()) {
          default_value = default_value_vec[instance_index];
        }
        value_vec[instance_index] = default_value;
      } else {
        value_vec[instance_index] = flag_vec[instance_index];
      }
    }
  }
  return value_vec;
}

Result<void> CheckSnapshotCompatible(
    const bool must_be_compatible,
    const std::map<int, GpuMode>& calculated_gpu_mode) {
  if (!must_be_compatible) {
    return {};
  }

  /*
   * TODO(kwstephenkim@): delete this block once virtio-fs is supported
   */
  CF_EXPECTF(
      gflags::GetCommandLineFlagInfoOrDie("enable_virtiofs").current_value ==
          "false",
      "--enable_virtiofs should be false for snapshot, consider \"{}\"",
      "--enable_virtiofs=false");

  /*
   * TODO(khei@): delete this block once usb is supported
   */
  CF_EXPECTF(gflags::GetCommandLineFlagInfoOrDie("enable_usb").current_value ==
                 "false",
             "--enable_usb should be false for snapshot, consider \"{}\"",
             "--enable_usb=false");

  /*
   * TODO(kwstephenkim@): delete this block once 3D gpu mode snapshots are
   * supported
   */
  for (const auto& [instance_index, instance_gpu_mode] : calculated_gpu_mode) {
    CF_EXPECTF(
        instance_gpu_mode == GpuMode::GuestSwiftshader,
        "Only 2D guest_swiftshader is supported for snapshot. Consider \"{}\"",
        "--gpu_mode=guest_swiftshader");
  }
  return {};
}

std::optional<std::string> EnvironmentUdsDir() {
  std::string environments_uds_dir =
      fmt::format("{}/cf_env_{}", TempDir(), getuid());
  if (DirectoryExists(environments_uds_dir) &&
      !CanAccess(environments_uds_dir, R_OK | W_OK | X_OK).has_value()) {
    return std::nullopt;
  }
  return environments_uds_dir;
}

std::optional<std::string> InstancesUdsDir() {
  std::string instances_uds_dir =
      fmt::format("{}/cf_avd_{}", TempDir(), getuid());
  if (DirectoryExists(instances_uds_dir) &&
      !CanAccess(instances_uds_dir, R_OK | W_OK | X_OK).has_value()) {
    return std::nullopt;
  }
  return instances_uds_dir;
}

template <typename T>
const std::vector<T>& PerInstanceOrEmpty(
    const std::vector<std::vector<T>>& per_instance, size_t instance_index) {
  static const std::vector<T> kEmpty;
  if (per_instance.empty()) {
    return kEmpty;
  }
  const size_t idx = instance_index < per_instance.size() ? instance_index : 0;
  return per_instance[idx];
}

template <typename T>
T ValueForIndex(const FromGflags<T>& flag, size_t instance_index) {
  return flag.values[instance_index < flag.values.size() ? instance_index : 0];
}

template <typename T>
bool IsDefaultForIndex(const FromGflags<T>& flag, size_t instance_index) {
  if (flag.is_default_values.empty()) {
    return flag.is_default;
  }
  return flag.is_default_values[instance_index < flag.is_default_values.size()
                                    ? instance_index
                                    : 0];
}

template <typename T>
T ResolveGuestConfigFlag(const ArgsWithAppliedConfig& applied_args,
                         const char* flag_name, size_t instance_index,
                         bool is_default_for_index, const T& flag_value,
                         const std::optional<T>& guest_default) {
  if (guest_default.has_value() && is_default_for_index &&
      !applied_args.HasExplicitPresetFlag(instance_index, flag_name)) {
    return *guest_default;
  }
  return flag_value;
}

}  // namespace

Result<CuttlefishConfig> InitializeCuttlefishConfiguration(
    const std::string& root_dir, const std::vector<GuestConfig>& guest_configs,
    const std::vector<const ConfigFragment*>& fragments,
    const FetcherConfigs& fetcher_configs, const BootImageFlag& boot_image,
    const InitramfsPathFlag& initramfs_path, const KernelPathFlag& kernel_path,
    const SuperImageFlag& super_image,
    const SystemImageDirFlag& system_image_dir,
    const VendorBootImageFlag& vendor_boot_image,
    const VmManagerFlag& vm_manager_flag, const Defaults& defaults,
    const std::vector<CuttlefishConfig::DisplayConfig>& cli_display_configs,
    const std::vector<std::vector<CuttlefishConfig::DisplayConfig>>&
        preset_display_configs,
    const std::vector<std::vector<CuttlefishConfig::MediaConfig>>&
        all_media_configs,
    const std::vector<CuttlefishConfig::TouchpadConfig>& touchpad_configs,
    const std::vector<std::vector<CuttlefishConfig::TouchpadConfig>>&
        preset_touchpad_configs,
    const ArgsWithAppliedConfig& applied_args) {
  CF_TRACE("InitializeCuttlefishConfiguration");

  CuttlefishConfig tmp_config_obj;
  // If a snapshot path is provided, do not read all flags to set up the config.
  // Instead, read the config that was saved at time of snapshot and restore
  // that for this run.
  // TODO (khei@/kwstephenkim@): b/310034839
  const std::string snapshot_path = FLAGS_snapshot_path;
  if (!snapshot_path.empty()) {
    const std::string snapshot_path_config =
        snapshot_path + "/assembly/cuttlefish_config.json";
    tmp_config_obj.LoadFromFile(snapshot_path_config.c_str());
    tmp_config_obj.set_snapshot_path(snapshot_path);
    return tmp_config_obj;
  }

  for (const ConfigFragment* const fragment : fragments) {
    CF_EXPECTF(tmp_config_obj.SaveFragment(*fragment),
               "Failed to save fragment '{}'", fragment->Name());
  }
  const DisplaysConfigsFragment displays_fragment(cli_display_configs);
  CF_EXPECTF(tmp_config_obj.SaveFragment(displays_fragment),
             "Failed to save fragment '{}'", displays_fragment.Name());
  const MediaConfigsFragment media_fragment(all_media_configs);
  CF_EXPECTF(tmp_config_obj.SaveFragment(media_fragment),
             "Failed to save fragment '{}'", media_fragment.Name());

  tmp_config_obj.set_root_dir(root_dir);

  tmp_config_obj.set_environments_uds_dir(
      EnvironmentUdsDir().value_or(tmp_config_obj.environments_dir()));
  tmp_config_obj.set_instances_uds_dir(
      InstancesUdsDir().value_or(tmp_config_obj.instances_dir()));

  auto instance_nums =
      CF_EXPECT(InstanceNumsCalculator().FromGlobalGflags().Calculate());

  // TODO(weihsu), b/250988697: moved bootconfig_supported and hctr2_supported
  // into each instance, but target_arch is still in todo
  // target_arch should be in instance later
  std::unique_ptr<vm_manager::VmManager> vmm =
      GetVmManager(vm_manager_flag.Mode(), guest_configs[0].target_arch);
  tmp_config_obj.set_vm_manager(vm_manager_flag.Mode());
  tmp_config_obj.set_ap_vm_manager(ToString(vm_manager_flag.Mode()) +
                                   "_openwrt");

  NativeFilesystem fs;
  if (guest_configs[0].ti50_emulator.empty() ||
      IsLegacyTi50Emulator(
          DefaultHostArtifactsPath(guest_configs[0].ti50_emulator), fs)) {
    const std::string secure_env_path = SecureEnvBinary();
    std::string default_secure =
        "oemlock,guest_keymint_insecure,guest_gatekeeper_insecure";
    if (SecureEnvSupportsWeaver(secure_env_path)) {
      default_secure += ",weaver";
    } else {
      VLOG(0) << "Disabling default Weaver HAL because '" << secure_env_path
              << "' does not support --weaver_fd_out";
    }
    SetCommandLineOptionWithMode("secure_hals", default_secure.c_str(),
                                 google::FlagSettingMode::SET_FLAGS_DEFAULT);
  } else {
    // Keep host secure_env's oemlock on /dev/hvc10 and disable
    // Cuttlefish's KeyMint and Gatekeeper vendor APEXes in favor of the
    // Desktop Trusty VM and Ti50 HALs.
    static constexpr char kTi50Secure[] =
        "oemlock,guest_keymint_none,guest_gatekeeper_none";
    SetCommandLineOptionWithMode("secure_hals", kTi50Secure,
                                 google::FlagSettingMode::SET_FLAGS_DEFAULT);
  }
  auto secure_hals = CF_EXPECT(ParseSecureHals(FLAGS_secure_hals));
  CF_EXPECT(ValidateSecureHals(secure_hals));
  tmp_config_obj.set_secure_hals(secure_hals);

  ExtraKernelCmdlineFlag extra_kernel_cmdline_value =
      ExtraKernelCmdlineFlag::FromGlobalGflags();
  tmp_config_obj.set_extra_kernel_cmdline(
      extra_kernel_cmdline_value.ForIndex(0));

  if (FLAGS_track_host_tools_crc) {
    tmp_config_obj.set_host_tools_version(HostToolsCrc());
  }

  tmp_config_obj.set_gem5_debug_flags(FLAGS_gem5_debug_flags);

  tmp_config_obj.set_sig_server_address(FLAGS_webrtc_sig_server_addr);

  std::optional<bool> guest_config_mac80211_hwsim =
      guest_configs[0].enforce_mac80211_hwsim;
  if (guest_config_mac80211_hwsim.has_value()) {
    tmp_config_obj.set_virtio_mac80211_hwsim(*guest_config_mac80211_hwsim);
  } else {
    tmp_config_obj.set_virtio_mac80211_hwsim(!VmManagerIsQemu(tmp_config_obj));
  }

  if ((FLAGS_ap_rootfs_image.empty()) != (FLAGS_ap_kernel_image.empty())) {
    LOG(FATAL) << "Either both ap_rootfs_image and ap_kernel_image should be "
                  "set or neither should be set.";
  }
  // If user input multiple values, we only take the 1st value and shared with
  // all instances
  std::string ap_rootfs_image = "";
  if (!FLAGS_ap_rootfs_image.empty()) {
    ap_rootfs_image =
        std::vector<std::string>(absl::StrSplit(FLAGS_ap_rootfs_image, ','))[0];
  }

  tmp_config_obj.set_ap_rootfs_image(ap_rootfs_image);
  tmp_config_obj.set_ap_kernel_image(FLAGS_ap_kernel_image);

  // get flag default values and store into map
  auto name_to_default_value = CurrentFlagsToDefaultValue();
  // old flags but vectorized for multi-device instances
  int32_t instances_size = instance_nums.size();

  // netsim flags allow all radios or selecting a specific radio
  std::vector<bool> netsim_all_radios_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(netsim));
  std::vector<bool> netsim_uwb_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(netsim_uwb));
  bool any_netsim_uwb = std::any_of(
      netsim_uwb_vec.begin(), netsim_uwb_vec.end(), [](bool e) { return e; });
  std::vector<bool> netsim_nfc_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(netsim_nfc));
  bool any_netsim_nfc = std::any_of(
      netsim_nfc_vec.begin(), netsim_nfc_vec.end(), [](bool e) { return e; });
  std::vector<bool> netsim_modem_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(netsim_modem));

  bool any_not_netsim_uwb = false;
  bool any_not_netsim_nfc = false;
  for (int32_t i = 0; i < instances_size; ++i) {
    any_not_netsim_uwb |= !netsim_all_radios_vec[i] && !netsim_uwb_vec[i];
    any_not_netsim_nfc |= !netsim_all_radios_vec[i] && !netsim_nfc_vec[i];
  }

  std::vector<bool> enable_host_bluetooth_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_host_bluetooth));

  // end of vectorize ap_rootfs_image, ap_kernel_image, wmediumd_config

  tmp_config_obj.set_enable_automotive_proxy(FLAGS_enable_automotive_proxy);

  const FromGflags<bool> enable_vhal_proxy_server_flag =
      CF_EXPECT(BoolFromGlobalGflags(
          gflags::GetCommandLineFlagInfoOrDie("enable_vhal_proxy_server"),
          "enable_vhal_proxy_server"));
  CF_EXPECT(!enable_vhal_proxy_server_flag.values.empty());

  std::vector<std::string> enable_car_audiocontrol_proxy_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(enable_car_audiocontrol_proxy));

  std::vector<std::string> gnss_file_paths =
      CF_EXPECT(GET_FLAG_STR_VALUE(gnss_file_path));
  std::vector<std::string> fixed_location_file_paths =
      CF_EXPECT(GET_FLAG_STR_VALUE(fixed_location_file_path));
  const FromGflags<int> x_res_flag = CF_EXPECT(IntFromGlobalGflags(
      gflags::GetCommandLineFlagInfoOrDie("x_res"), "x_res"));
  CF_EXPECT(!x_res_flag.values.empty());
  const FromGflags<int> y_res_flag = CF_EXPECT(IntFromGlobalGflags(
      gflags::GetCommandLineFlagInfoOrDie("y_res"), "y_res"));
  CF_EXPECT(!y_res_flag.values.empty());
  std::vector<int> dpi_vec = CF_EXPECT(GET_FLAG_INT_VALUE(dpi));
  std::vector<int> refresh_rate_hz_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(refresh_rate_hz));
  std::vector<std::string> overlays_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(overlays));
  MemoryMbFlag memory_mb_values = CF_EXPECT(MemoryMbFlag::FromGlobalGflags());
  std::vector<int> camera_server_port_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(camera_server_port));
  std::vector<int> vsock_guest_cid_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(vsock_guest_cid));
  std::vector<std::string> vsock_guest_group_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(vsock_guest_group));
  const bool has_vsock_guest_group =
      std::any_of(vsock_guest_group_vec.begin(), vsock_guest_group_vec.end(),
                  [](const std::string& group) { return !group.empty(); });
  CpusFlag cpus_values = CF_EXPECT(CpusFlag::FromGlobalGflags());
  BlankDataImageMbFlag blank_data_image_mb_values = CF_EXPECT(
      BlankDataImageMbFlag::FromGlobalGflags(guest_configs, applied_args));
  std::vector<int> gdb_port_vec = CF_EXPECT(GET_FLAG_INT_VALUE(gdb_port));
  std::vector<std::string> setupwizard_mode_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(setupwizard_mode));
  std::vector<std::string> userdata_format_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(userdata_format));
  GuestEnforceSecurityFlag guest_enforce_security_values =
      CF_EXPECT(GuestEnforceSecurityFlag::FromGlobalGflags());
  std::vector<std::string> serial_number_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(serial_number));
  std::vector<bool> use_random_serial_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(use_random_serial));
  UseCvdallocFlag use_cvdalloc_values =
      CF_EXPECT(UseCvdallocFlag::FromGlobalGflags(defaults, guest_configs));
  UseSdcardFlag use_sdcard_values =
      CF_EXPECT(UseSdcardFlag::FromGlobalGflags());
  std::vector<bool> pause_in_bootloader_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(pause_in_bootloader));
  std::vector<std::string> uuid_vec = CF_EXPECT(GET_FLAG_STR_VALUE(uuid));
  DaemonFlag daemon_values = CF_EXPECT(DaemonFlag::FromGlobalGflags());
  std::vector<bool> enable_minimal_mode_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_minimal_mode));
  std::vector<bool> enable_modem_simulator_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_modem_simulator));
  std::vector<int> modem_simulator_count_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(modem_simulator_count));
  std::vector<int> modem_simulator_sim_type_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(modem_simulator_sim_type));
  std::vector<bool> console_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(console));
  std::vector<bool> enable_audio_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_audio));
  std::vector<bool> enable_usb_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_usb));
  std::vector<bool> start_gnss_proxy_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(start_gnss_proxy));
  std::vector<bool> start_webrtc_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(start_webrtc));
  std::vector<bool> enable_bootanimation_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_bootanimation));

  std::vector<std::string> extra_bootconfig_args_base64_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(extra_bootconfig_args_base64));
  std::vector<std::string> extra_bootconfig_args_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(extra_bootconfig_args));

  std::vector<bool> record_screen_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(record_screen));
  std::vector<std::string> gem5_debug_file_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gem5_debug_file));
  std::vector<std::string> mte_vec = CF_EXPECT(GET_FLAG_STR_VALUE(mte));
  std::vector<bool> enable_kernel_log_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_kernel_log));
  std::vector<bool> kgdb_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(kgdb));
  std::vector<std::string> boot_slot_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(boot_slot));
  std::vector<std::string> webrtc_assets_dir_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(webrtc_assets_dir));
  std::vector<std::string> tcp_port_range_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(tcp_port_range));
  std::vector<std::string> udp_port_range_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(udp_port_range));
  std::vector<int> webrtc_frame_repeat_interval_ms_vec =
      CF_EXPECT(GET_FLAG_INT_VALUE(webrtc_frame_repeat_interval_ms));
  std::vector<bool> vhost_net_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(vhost_net));
  std::vector<std::string> vhost_user_vsock_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(vhost_user_vsock));
  std::vector<bool> enable_pkvm_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_pkvm));
  std::vector<std::string> ril_dns_vec = CF_EXPECT(GET_FLAG_STR_VALUE(ril_dns));
  std::vector<bool> enable_jcard_simulator_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_jcard_simulator));

  // At this time, FLAGS_enable_sandbox comes from SetDefaultFlagsForCrosvm
  std::vector<bool> enable_sandbox_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_sandbox));
  std::vector<bool> enable_virtiofs_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_virtiofs));

  GpuModeFlag gpu_mode_values = CF_EXPECT(GpuModeFlag::FromGlobalGflags());
  std::map<int, GpuMode> calculated_gpu_mode_vec;
  std::vector<std::string> gpu_vhost_user_mode_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gpu_vhost_user_mode));
  std::vector<std::string> gpu_renderer_features_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gpu_renderer_features));
  GpuContextTypesFlag gpu_context_types_values =
      CF_EXPECT(GpuContextTypesFlag::FromGlobalGflags());
  std::vector<std::string> guest_hwui_renderer_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(guest_hwui_renderer));
  std::vector<std::string> guest_renderer_preload_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(guest_renderer_preload));
  std::vector<std::string> guest_vulkan_driver_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(guest_vulkan_driver));
  std::vector<std::string> frames_socket_path_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(frames_socket_path));

  std::vector<std::string> gpu_capture_binary_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gpu_capture_binary));
  RestartSubprocessesFlag restart_subprocesses_values =
      CF_EXPECT(RestartSubprocessesFlag::FromGlobalGflags());
  std::vector<std::string> hwcomposer_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(hwcomposer));
  std::vector<bool> enable_gpu_udmabuf_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_gpu_udmabuf));
  std::vector<bool> smt_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(smt));
  std::vector<std::string> crosvm_binary_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(crosvm_binary));
  std::vector<std::string> crosvm_acpi_table_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(crosvm_acpi_table));
  std::vector<std::string> crosvm_device_tree_overlay_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(crosvm_device_tree_overlay));
  std::vector<std::string> crosvm_file_backed_mapping_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(crosvm_file_backed_mapping));
  std::vector<std::string> crosvm_file_backed_mapping_base64_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(crosvm_file_backed_mapping_base64));
  const std::vector<std::string> dice_handover_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(dice_handover));
  std::vector<std::string> seccomp_policy_dir_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(seccomp_policy_dir));
  QemuBinaryDirFlag qemu_binary_dir_values =
      CF_EXPECT(QemuBinaryDirFlag::FromGlobalGflags());

  // new instance specific flags (moved from common flags)
  std::vector<std::string> gem5_binary_dir_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gem5_binary_dir));
  std::vector<std::string> gem5_checkpoint_dir_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(gem5_checkpoint_dir));
  DataPolicyFlag data_policy_values =
      CF_EXPECT(DataPolicyFlag::FromGlobalGflags());

  // multi-virtual-device multi-display proto input
  DisplaysProtoFlag instances_display_configs =
      CF_EXPECT(DisplaysProtoFlag::FromGlobalGflags());

  std::vector<bool> use_balloon_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(crosvm_use_balloon));
  std::vector<bool> use_rng_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(crosvm_use_rng));
  std::vector<bool> use_pmem_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(use_pmem));
  const std::vector<bool> hugepages_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(crosvm_hugepages));
  std::vector<bool> enable_display_server_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_display_server));
  std::vector<std::string> device_external_network_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(device_external_network));

  std::vector<bool> fail_fast_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(fail_fast));

  VhostUserBlockFlag vhost_user_block_values =
      CF_EXPECT(VhostUserBlockFlag::FromGlobalGflags(vm_manager_flag));
  const VhostUserRtcFlag vhost_user_rtc_values =
      CF_EXPECT(VhostUserRtcFlag::FromGlobalGflags(vm_manager_flag));

  McuConfigPathFlag mcu_config_paths = McuConfigPathFlag::FromGlobalGflags();

  std::vector<std::string> vcpu_config_vec =
      CF_EXPECT(GET_FLAG_STR_VALUE(vcpu_config_path));

  std::vector<bool> enable_tap_devices_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_tap_devices));

  std::string default_enable_sandbox = "";
  std::string default_enable_virtiofs = "";
  std::string comma_str = "";

  CF_EXPECT(FLAGS_use_overlay || instance_nums.size() == 1,
            "`--use_overlay=false` is incompatible with multiple instances");
  CF_EXPECT(!instance_nums.empty(), "Requires at least one instance.");

  auto rootcanal_instance_num = *instance_nums.begin() - 1;
  if (FLAGS_rootcanal_instance_num > 0) {
    rootcanal_instance_num = FLAGS_rootcanal_instance_num - 1;
  }
  tmp_config_obj.set_rootcanal_args(FLAGS_rootcanal_args);
  tmp_config_obj.set_rootcanal_hci_port(7300 + rootcanal_instance_num);
  tmp_config_obj.set_rootcanal_link_port(7400 + rootcanal_instance_num);
  tmp_config_obj.set_rootcanal_test_port(7500 + rootcanal_instance_num);
  tmp_config_obj.set_rootcanal_link_ble_port(7600 + rootcanal_instance_num);
  VLOG(0) << "rootcanal_instance_num: " << rootcanal_instance_num;
  VLOG(0) << "launch rootcanal: " << (FLAGS_rootcanal_instance_num <= 0);

  tmp_config_obj.set_casimir_args(FLAGS_casimir_args);
  auto casimir_instance_num = *instance_nums.begin() - 1;
  if (FLAGS_casimir_instance_num > 0) {
    casimir_instance_num = FLAGS_casimir_instance_num - 1;
  }
  tmp_config_obj.set_casimir_nci_port(7800 + casimir_instance_num);
  tmp_config_obj.set_casimir_rf_port(7900 + casimir_instance_num);
  VLOG(0) << "casimir_instance_num: " << casimir_instance_num;
  VLOG(0) << "launch casimir: " << (FLAGS_casimir_instance_num <= 0);

  int netsim_instance_num = *instance_nums.begin() - 1;
  tmp_config_obj.set_netsim_instance_num(netsim_instance_num);
  VLOG(0) << "netsim_instance_num: " << netsim_instance_num;
  tmp_config_obj.set_netsim_args(FLAGS_netsim_args);
  // netsim built-in connector will forward packets to another daemon instance,
  // filling the role of bluetooth_connector when is_bt_netsim is true.
  auto netsim_connector_instance_num = netsim_instance_num;
  if (netsim_instance_num != rootcanal_instance_num) {
    netsim_connector_instance_num = rootcanal_instance_num;
  }
  tmp_config_obj.set_netsim_connector_instance_num(
      netsim_connector_instance_num);

  // crosvm should create fifos for UWB
  auto pica_instance_num = *instance_nums.begin() - 1;
  if (FLAGS_pica_instance_num > 0) {
    pica_instance_num = FLAGS_pica_instance_num - 1;
  }
  tmp_config_obj.set_enable_host_uwb(FLAGS_enable_host_uwb || any_netsim_uwb);
  tmp_config_obj.set_enable_host_nfc(FLAGS_enable_host_nfc || any_netsim_nfc);
  tmp_config_obj.set_enable_host_nfc_connector(FLAGS_enable_host_nfc &&
                                               any_not_netsim_nfc);

  tmp_config_obj.set_pica_uci_port(7000 + pica_instance_num);
  VLOG(0) << "launch pica: " << (FLAGS_pica_instance_num <= 0);

  tmp_config_obj.set_straced_host_executables(
      absl::StrSplit(FLAGS_straced_host_executables, ',', absl::SkipEmpty()));

  tmp_config_obj.set_kvm_path(FLAGS_kvm_path);
  tmp_config_obj.set_vhost_vsock_path(FLAGS_vhost_vsock_path);

  // Environment specific configs
  // Currently just setting for the default environment
  auto environment_name =
      std::string("env-") + std::to_string(instance_nums[0]);
  auto mutable_env_config = tmp_config_obj.ForEnvironment(environment_name);
  auto env_config = const_cast<const CuttlefishConfig&>(tmp_config_obj)
                        .ForEnvironment(environment_name);

  mutable_env_config.set_group_uuid(time(0));

  std::vector<bool> enable_wifi_vec =
      CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_wifi));
  bool enable_wifi = std::any_of(enable_wifi_vec.begin(), enable_wifi_vec.end(),
                                 [](bool e) { return e; });
  mutable_env_config.set_enable_wifi(enable_wifi);

  mutable_env_config.set_vhost_user_mac80211_hwsim(
      FLAGS_vhost_user_mac80211_hwsim);

  mutable_env_config.set_wmediumd_config(FLAGS_wmediumd_config);

  // Start wmediumd process for the first instance if
  // vhost_user_mac80211_hwsim is not specified.
  const bool start_wmediumd = tmp_config_obj.virtio_mac80211_hwsim() &&
                              FLAGS_vhost_user_mac80211_hwsim.empty() &&
                              enable_wifi;
  if (start_wmediumd) {
    auto vhost_user_socket_path =
        env_config.PerEnvironmentUdsPath("vhost_user_mac80211");
    auto wmediumd_api_socket_path =
        env_config.PerEnvironmentUdsPath("wmediumd_api_server");

    if (!instance_nums.empty()) {
      mutable_env_config.set_wmediumd_mac_prefix(5554);
    }
    mutable_env_config.set_vhost_user_mac80211_hwsim(vhost_user_socket_path);
    mutable_env_config.set_wmediumd_api_server_socket(wmediumd_api_socket_path);

    mutable_env_config.set_start_wmediumd(true);
  } else {
    mutable_env_config.set_start_wmediumd(false);
  }

  const auto graphics_availability =
      GetGraphicsAvailabilityWithSubprocessCheck();

  // Instance specific configs
  bool is_first_instance = true;
  int instance_index = 0;
  auto num_to_webrtc_device_id_flag_map =
      CF_EXPECT(CreateNumToWebrtcDeviceIdMap(tmp_config_obj, instance_nums,
                                             FLAGS_webrtc_device_id));
  if (!FLAGS_serial_number.empty()) {
    size_t provided_serials_cnt = std::count(FLAGS_serial_number.begin(),
                                             FLAGS_serial_number.end(), ',') +
                                  1;
    CF_EXPECTF(
        provided_serials_cnt == 1 || provided_serials_cnt == instances_size,
        "Must have a single serial number prefix or one serial number per "
        "instance, have {} but expectected {}",
        provided_serials_cnt, instances_size);
    if (provided_serials_cnt == 1 && instances_size > 1) {
      // Make sure the serial numbers are different when running multiple
      // instances and using the default value for the flag
      for (size_t i = 0; i < instance_nums.size(); ++i) {
        serial_number_vec[i] += std::to_string(instance_nums[i]);
      }
    }
  }
  for (const auto& num : instance_nums) {
    auto instance = tmp_config_obj.ForInstance(num);
    auto const_instance =
        const_cast<const CuttlefishConfig&>(tmp_config_obj).ForInstance(num);

    instance.set_use_cvdalloc(use_cvdalloc_values.ForIndex(instance_index));

    IfaceConfig iface_config =
        CF_EXPECT(DefaultNetworkInterfaces(const_instance));

    instance.set_crosvm_use_balloon(use_balloon_vec[instance_index]);
    instance.set_crosvm_use_rng(use_rng_vec[instance_index]);
    instance.set_use_pmem(use_pmem_vec[instance_index]);
    instance.set_crosvm_hugepages(hugepages_vec[instance_index]);
    instance.set_enable_display_server(
        enable_display_server_vec[instance_index]);
    instance.set_bootconfig_supported(
        guest_configs[instance_index].bootconfig_supported);
    instance.set_enable_mouse(guest_configs[instance_index].mouse_supported);
    instance.set_enable_gamepad(
        guest_configs[instance_index].gamepad_supported);
    if (guest_configs[instance_index].custom_keyboard_config.has_value()) {
      instance.set_custom_keyboard_config(
          guest_configs[instance_index].custom_keyboard_config.value());
    }
    if (guest_configs[instance_index].domkey_mapping_config.has_value()) {
      instance.set_domkey_mapping_config(
          guest_configs[instance_index].domkey_mapping_config.value());
    }
    instance.set_filename_encryption_mode(
        guest_configs[instance_index].hctr2_supported ? "hctr2" : "cts");
    instance.set_enable_audio(enable_audio_vec[instance_index]);
    instance.set_enable_usb(enable_usb_vec[instance_index]);
    instance.set_enable_gnss_grpc_proxy(start_gnss_proxy_vec[instance_index]);
    bool enable_webrtc = start_webrtc_vec[instance_index];
    if (!enable_webrtc && tmp_config_obj.vm_manager() == VmmMode::kCrosvm) {
      // This is an error, but warn as to not break existing configs.
      LOG(WARNING) << "Ignoring --start_webrtc=false: crosvm requires "
                      "the webrtc streamer";
      enable_webrtc = true;
    }
    instance.set_enable_webrtc(enable_webrtc);
    instance.set_enable_bootanimation(enable_bootanimation_vec[instance_index]);

    instance.set_extra_bootconfig_args(
        extra_bootconfig_args_vec[instance_index]);
    if (!extra_bootconfig_args_base64_vec[instance_index].empty()) {
      std::vector<uint8_t> decoded_args = CF_EXPECT(
          DecodeBase64(extra_bootconfig_args_base64_vec[instance_index]));
      std::string decoded_args_str(decoded_args.begin(), decoded_args.end());
      instance.set_extra_bootconfig_args(decoded_args_str);
    }

    instance.set_record_screen(record_screen_vec[instance_index]);
    instance.set_gem5_debug_file(gem5_debug_file_vec[instance_index]);
    Mte mte = CF_EXPECT(ParseMte(mte_vec[instance_index]));
    if (mte != Mte::kOff) {
      CF_EXPECT_EQ(guest_configs[instance_index].target_arch, Arch::Arm64,
                   "--mte requires an arm64 guest");
    }
    instance.set_mte(mte);
    instance.set_enable_kernel_log(enable_kernel_log_vec[instance_index]);
    if (!boot_slot_vec[instance_index].empty()) {
      instance.set_boot_slot(boot_slot_vec[instance_index]);
    }

    instance.set_crosvm_binary(crosvm_binary_vec[instance_index]);
    // These three options carry paths for some files on the host.
    // Resolve relative paths by finding them in system_image_dir here.
    // We only handle the case of at most one path for each of them.
    const std::string cur_system_image_dir =
        system_image_dir.ForIndex(instance_index);
    // --crosvm_acpi_table accepts a bare path.
    instance.set_crosvm_acpi_table(CF_EXPECT(ResolveSystemImageDirPath(
        crosvm_acpi_table_vec[instance_index], cur_system_image_dir,
        "--crosvm_acpi_table")));
    instance.set_crosvm_device_tree_overlay(
        CF_EXPECT(ResolveCrosvmDeviceTreeOverlayPath(
            crosvm_device_tree_overlay_vec[instance_index],
            cur_system_image_dir)));
    std::string crosvm_file_backed_mapping =
        crosvm_file_backed_mapping_vec[instance_index];
    if (!crosvm_file_backed_mapping_base64_vec[instance_index].empty()) {
      std::vector<uint8_t> decoded_mapping = CF_EXPECT(
          DecodeBase64(crosvm_file_backed_mapping_base64_vec[instance_index]));
      crosvm_file_backed_mapping.assign(decoded_mapping.begin(),
                                        decoded_mapping.end());
    }
    instance.set_crosvm_file_backed_mapping(
        CF_EXPECT(ResolveCrosvmFileBackedMappingPath(crosvm_file_backed_mapping,
                                                     cur_system_image_dir)));
    const std::optional<DiceHandoverCrosvmArgs> dice_args =
        CF_EXPECT(ResolveDiceHandoverCrosvmArgs(
            dice_handover_vec[instance_index],
            guest_configs[instance_index].open_dice, cur_system_image_dir,
            crosvm_file_backed_mapping, crosvm_acpi_table_vec[instance_index],
            crosvm_device_tree_overlay_vec[instance_index]));
    if (dice_args.has_value()) {
      instance.set_crosvm_file_backed_mapping(dice_args->file_backed_mapping);
      if (dice_args->acpi_table.has_value()) {
        instance.set_crosvm_acpi_table(*dice_args->acpi_table);
      }
      if (dice_args->device_tree_overlay.has_value()) {
        instance.set_crosvm_device_tree_overlay(
            *dice_args->device_tree_overlay);
      }
    }
    instance.set_seccomp_policy_dir(seccomp_policy_dir_vec[instance_index]);
    instance.set_qemu_binary_dir(
        qemu_binary_dir_values.ForIndex(instance_index));

    // wifi, bluetooth, Thread, connectivity setup

    instance.set_vhost_net(vhost_net_vec[instance_index]);
    instance.set_openthread_node_id(num);

    // end of wifi, bluetooth, Thread, connectivity setup

    instance.set_audio_output_streams_count(
        guest_configs[instance_index].output_audio_streams_count);
    const std::optional<::cuttlefish::config::Audio>& audio_settings =
        guest_configs[instance_index].audio_settings;
    if (audio_settings.has_value()) {
      instance.set_audio_settings(audio_settings.value());
    }

    // jcardsim
    instance.set_enable_jcard_simulator(
        enable_jcard_simulator_vec[instance_index]);

    if (enable_jcard_simulator_vec[instance_index]) {
      const auto& secure_hals = CF_EXPECT(tmp_config_obj.secure_hals());
      if (0 == secure_hals.count(SecureHal::kGuestStrongboxInsecure)) {
        // When the enable_jcard_simulator flag is enabled, include the keymint
        // and secure_element hals, which interact with jcard simulator.
        static constexpr char kDefaultSecure[] =
            "oemlock,guest_keymint_insecure,guest_gatekeeper_insecure,guest_"
            "strongbox_insecure";

        auto secure_hals = CF_EXPECT(ParseSecureHals(kDefaultSecure));
        CF_EXPECT(ValidateSecureHals(secure_hals));
        tmp_config_obj.set_secure_hals(secure_hals);
      }
    }

    if (vhost_user_vsock_vec[instance_index] == kVhostUserVsockModeAuto) {
      if (guest_configs[instance_index].vhost_user_vsock) {
        // The android target requested it
        instance.set_vhost_user_vsock(true);
      } else if (has_vsock_guest_group) {
        // Guest-to-guest communication is requested via vsock_guest_group
        instance.set_vhost_user_vsock(true);
      } else if (CanUseIsolatedKernelVsock()) {
        // Running in an isolated (local) VSOCK network namespace with usable
        // kernel vhost-vsock support
        instance.set_vhost_user_vsock(false);
      } else {
        // Default to using vhost_user with the supported VMMs
        instance.set_vhost_user_vsock(VmManagerIsCrosvm(tmp_config_obj) ||
                                      VmManagerIsQemu(tmp_config_obj));
      }
    } else if (vhost_user_vsock_vec[instance_index] ==
               kVhostUserVsockModeTrue) {
      CF_EXPECT(
          VmManagerIsCrosvm(tmp_config_obj) || VmManagerIsQemu(tmp_config_obj),
          "For now, only crosvm and qemu support vhost_user_vsock");
      instance.set_vhost_user_vsock(true);
    } else if (vhost_user_vsock_vec[instance_index] ==
               kVhostUserVsockModeFalse) {
      CF_EXPECT(vsock_guest_group_vec[instance_index].empty(),
                "--vsock_guest_group requires --vhost_user_vsock");
      instance.set_vhost_user_vsock(false);
    } else {
      return CF_ERRF(
          "--vhost_user_vsock should be one of 'auto', 'true', 'false', but "
          "got '{}'",
          vhost_user_vsock_vec[instance_index]);
    }

    if (VmManagerIsCrosvm(tmp_config_obj) || VmManagerIsQemu(tmp_config_obj)) {
      instance.set_multiport_consoles(
          guest_configs[instance_index].multiport_consoles);
    }

    if (enable_pkvm_vec[instance_index]) {
      CF_EXPECT_EQ(tmp_config_obj.vm_manager(), VmmMode::kCrosvm,
                   "Only crosvm supports --enable_pkvm");
      CF_EXPECT_EQ(guest_configs[instance_index].target_arch, Arch::Arm64,
                   "--enable_pkvm requires an arm64 guest");
    }
    instance.set_enable_pkvm(enable_pkvm_vec[instance_index]);

    if (!serial_number_vec[instance_index].empty()) {
      instance.set_serial_number(serial_number_vec[instance_index]);
    } else if (use_random_serial_vec[instance_index]) {
      instance.set_serial_number(
          RandomSerialNumber("CFCVD" + std::to_string(num)));
    } else {
      instance.set_serial_number(StrForInstance("CUTTLEFISHCVD", num));
    }

    instance.set_grpc_socket_path(const_instance.PerInstanceGrpcSocketPath(""));

    // call this before all stuff that has vsock server: e.g. touchpad,
    // keyboard, etc
    const auto vsock_guest_cid =
        vsock_guest_cid_vec[instance_index] + num - GetInstance();
    instance.set_vsock_guest_cid(vsock_guest_cid);
    auto calc_vsock_port = [vsock_guest_cid](const int base_port) {
      // a base (vsock) port is like 9600 for modem_simulator, etc
      return cuttlefish::GetVsockServerPort(base_port, vsock_guest_cid);
    };

    const auto vsock_guest_group = vsock_guest_group_vec[instance_index];
    instance.set_vsock_guest_group(vsock_guest_group);

    instance.set_session_id(iface_config.mobile_tap.session_id);

    instance.set_cpus(cpus_values.ForIndex(instance_index));
    // make sure all instances have multiple of 2 then SMT mode
    // if any of instance doesn't have multiple of 2 then NOT SMT
    CF_EXPECT(!smt_vec[instance_index] ||
                  cpus_values.ForIndex(instance_index) % 2 == 0,
              "CPUs must be a multiple of 2 in SMT mode");
    instance.set_smt(smt_vec[instance_index]);

    // new instance specific flags (moved from common flags)
    CF_EXPECTF(instance_index < guest_configs.size(),
               "instance_index {} out of boundary {}", instance_index,
               guest_configs.size());
    instance.set_target_arch(guest_configs[instance_index].target_arch);
    instance.set_device_type(guest_configs[instance_index].device_type);
    instance.set_guest_android_version(
        guest_configs[instance_index].android_version_number);
    instance.set_console(console_vec[instance_index]);
    instance.set_kgdb(console_vec[instance_index] && kgdb_vec[instance_index]);
    instance.set_blank_data_image_mb(
        blank_data_image_mb_values.ForIndex(instance_index));
    instance.set_gdb_port(gdb_port_vec[instance_index]);
    instance.set_fail_fast(fail_fast_vec[instance_index]);
    instance.set_vhost_user_block(
        vhost_user_block_values.ForIndex(instance_index));
    const VhostUserRtcFlag::Options vhost_user_rtc =
        vhost_user_rtc_values.ForIndex(instance_index);
    instance.set_vhost_user_rtc_available_clocks(
        vhost_user_rtc.available_clocks);
    instance.set_vhost_user_rtc_alarm(vhost_user_rtc.alarm);

    std::vector<CuttlefishConfig::DisplayConfig> proto_displays;
    if (instances_display_configs.Config() &&
        instance_index < instances_display_configs.Config()->size()) {
      proto_displays = (*instances_display_configs.Config())[instance_index];
    }

    const int x_res = ValueForIndex(x_res_flag, instance_index);
    const int y_res = ValueForIndex(y_res_flag, instance_index);
    const bool x_res_explicit = !IsDefaultForIndex(x_res_flag, instance_index);
    const bool y_res_explicit = !IsDefaultForIndex(y_res_flag, instance_index);
    CF_EXPECTF(x_res >= 0 && y_res >= 0,
               "--x_res and --y_res must be >= 0, got x_res={}, y_res={}",
               x_res, y_res);
    CF_EXPECTF(dpi_vec[instance_index] >= 0, "--dpi must be >= 0, got {}",
               dpi_vec[instance_index]);
    if (proto_displays.empty() && cli_display_configs.empty()) {
      CF_EXPECTF(!(x_res_explicit && x_res > 0 && y_res <= 0) &&
                     !(y_res_explicit && y_res > 0 && x_res <= 0),
                 "Both --x_res and --y_res must be > 0 (or 0 for headless), "
                 "got x_res={}, y_res={}",
                 x_res, y_res);
    }

    std::optional<CuttlefishConfig::DisplayConfig> fallback_xy_res;
    if (x_res > 0 && y_res > 0) {
      const int dpi = dpi_vec[instance_index] > 0 ? dpi_vec[instance_index]
                                                  : CF_DEFAULTS_DISPLAY_DPI;
      fallback_xy_res = CuttlefishConfig::DisplayConfig{
          .width = x_res,
          .height = y_res,
          .dpi = dpi,
          .refresh_rate_hz = refresh_rate_hz_vec[instance_index],
          .overlays = overlays_vec[instance_index],
      };
    }
    instance.set_display_configs(ResolveDisplayConfigs(DisplayConfigInputs{
        .proto_displays = proto_displays,
        .cli_displays = cli_display_configs,
        .preset_displays =
            PerInstanceOrEmpty(preset_display_configs, instance_index),
        .guest_displays = guest_configs[instance_index].displays,
        .explicit_config_preset = applied_args.HasExplicitConfigFlag(),
        .explicit_config_xy_res =
            applied_args.HasExplicitPresetFlag(instance_index, "x_res") &&
            applied_args.HasExplicitPresetFlag(instance_index, "y_res"),
        .explicit_xy_res = x_res_explicit || y_res_explicit,
        .fallback_xy_res = fallback_xy_res,
    }));

    instance.set_touchpad_configs(ResolveTouchpadConfigs(
        touchpad_configs,
        PerInstanceOrEmpty(preset_touchpad_configs, instance_index),
        guest_configs[instance_index].touchpads,
        applied_args.HasExplicitConfigFlag()));

    const int memory_mb = ResolveGuestConfigFlag(
        applied_args, "memory_mb", instance_index,
        memory_mb_values.IsDefaultForIndex(instance_index),
        memory_mb_values.ForIndex(instance_index),
        guest_configs[instance_index].memory_mb);
    instance.set_memory_mb(memory_mb);
    instance.set_ddr_mem_mb(memory_mb * 1.2);
    CF_EXPECT(
        instance.set_setupwizard_mode(setupwizard_mode_vec[instance_index]));
    instance.set_userdata_format(userdata_format_vec[instance_index]);
    instance.set_guest_enforce_security(
        guest_enforce_security_values.ForIndex(instance_index));
    instance.set_pause_in_bootloader(pause_in_bootloader_vec[instance_index]);
    instance.set_run_as_daemon(daemon_values.ForIndex(instance_index));
    bool is_modem_netsim = netsim_all_radios_vec[instance_index] ||
                           netsim_modem_vec[instance_index];
    instance.set_enable_modem_simulator(
        enable_modem_simulator_vec[instance_index] &&
        !enable_minimal_mode_vec[instance_index] && !is_modem_netsim);
    instance.set_enable_modem_netsim(is_modem_netsim);
    instance.set_modem_simulator_instance_number(
        modem_simulator_count_vec[instance_index]);
    instance.set_modem_simulator_sim_type(
        modem_simulator_sim_type_vec[instance_index]);

    instance.set_enable_minimal_mode(enable_minimal_mode_vec[instance_index]);
    instance.set_camera_server_port(camera_server_port_vec[instance_index]);
    instance.set_gem5_binary_dir(gem5_binary_dir_vec[instance_index]);
    instance.set_gem5_checkpoint_dir(gem5_checkpoint_dir_vec[instance_index]);
    instance.set_data_policy(data_policy_values.ForIndex(instance_index));

    instance.set_has_wifi_card(enable_wifi_vec[instance_index]);
    instance.set_mobile_bridge_name(StrForInstance("cvd-mbr-", num));
    if (const_instance.use_cvdalloc()) {
      instance.set_wifi_bridge_name(std::string(kCvdallocWirelessBridgeName));
      instance.set_ethernet_bridge_name(
          std::string(kCvdallocEthernetBridgeName));
    } else {
      instance.set_wifi_bridge_name("cvd-wbr");
      instance.set_ethernet_bridge_name("cvd-ebr");
    }
    instance.set_mobile_tap_name(iface_config.mobile_tap.name);

    auto external_network_mode = CF_EXPECT(
        ParseExternalNetworkMode(device_external_network_vec[instance_index]));
    CF_EXPECT(external_network_mode == ExternalNetworkMode::kTap ||
                  external_network_mode == ExternalNetworkMode::kSlirp,
              "Unknown external_network_mode");
    instance.set_external_network_mode(external_network_mode);

    CF_EXPECT(ConfigureNetworkSettings(
        ril_dns_vec[instance_index], tmp_config_obj, const_instance, instance));

    bool use_non_bridged_wireless =
        (NetworkInterfaceExists(iface_config.non_bridged_wireless_tap.name) ||
         const_instance.use_cvdalloc()) &&
        tmp_config_obj.virtio_mac80211_hwsim();
    if (use_non_bridged_wireless) {
      instance.set_use_bridged_wifi_tap(false);
      instance.set_wifi_tap_name(iface_config.non_bridged_wireless_tap.name);
    } else {
      instance.set_use_bridged_wifi_tap(true);
      instance.set_wifi_tap_name(iface_config.bridged_wireless_tap.name);
    }

    instance.set_ethernet_tap_name(iface_config.ethernet_tap.name);

    // crosvm should create fifos for Bluetooth
    bool enable_host_bluetooth = enable_host_bluetooth_vec[instance_index];
    bool is_netsim_all = netsim_all_radios_vec[instance_index];
    bool is_bt_netsim = !VmManagerIsQemu(tmp_config_obj) || is_netsim_all ||
                        enable_host_bluetooth;
    // or is_bt_netsim is here for backwards compatibility only
    instance.set_has_bluetooth(enable_host_bluetooth || is_bt_netsim);
    // rootcanal and bt_connector should handle Bluetooth (instead of netsim)
    instance.set_enable_host_bluetooth_connector(enable_host_bluetooth &&
                                                 !is_bt_netsim);

    bool is_uwb_netsim = is_netsim_all || netsim_uwb_vec[instance_index];
    // netsim has its own connector for uwb
    instance.set_enable_host_uwb_connector(FLAGS_enable_host_uwb &&
                                           !is_uwb_netsim);

    bool is_nfc_netsim = is_netsim_all || netsim_nfc_vec[instance_index];
    bool is_any_netsim = is_netsim_all || is_bt_netsim || is_uwb_netsim ||
                         is_nfc_netsim || is_modem_netsim;

    instance.set_uuid(uuid_vec[instance_index]);

    instance.set_environment_name(environment_name);

    instance.set_modem_simulator_host_id(1000 + num);  // Must be 4 digits
    // the deprecated vnc was 6444 + num - 1, and qemu_vnc was vnc - 5900
    instance.set_qemu_vnc_server_port(544 + num - 1);
    instance.set_adb_host_port(6520 + num - 1);
    instance.set_adb_ip_and_port("0.0.0.0:" + std::to_string(6520 + num - 1));
    instance.set_fastboot_host_port(const_instance.adb_host_port());

    instance.set_enable_vhal_proxy_server(ResolveGuestConfigFlag(
        applied_args, "enable_vhal_proxy_server", instance_index,
        IsDefaultForIndex(enable_vhal_proxy_server_flag, instance_index),
        ValueForIndex(enable_vhal_proxy_server_flag, instance_index),
        guest_configs[instance_index].vhal_proxy_server_enabled));
    instance.set_vhal_proxy_server_port(
        cuttlefish::vhal_proxy_server::kDefaultEthPort + num - 1);
    const std::string& car_audiocontrol_proxy_mode =
        enable_car_audiocontrol_proxy_vec[instance_index];
    bool enable_car_audiocontrol_proxy = false;
    if (car_audiocontrol_proxy_mode == "auto") {
      enable_car_audiocontrol_proxy =
          guest_configs[instance_index].device_type == DeviceType::Auto &&
          FileExists(CarAudioControlProxyBinary());
    } else {
      enable_car_audiocontrol_proxy = CF_EXPECT(
          ParseBool(car_audiocontrol_proxy_mode,
                    "enable_car_audiocontrol_proxy"),
          "Expected true, false, or auto for --enable_car_audiocontrol_proxy");
      if (enable_car_audiocontrol_proxy) {
        const std::string binary = CarAudioControlProxyBinary();
        CF_EXPECTF(FileExists(binary),
                   "Failed to find car_audiocontrol_proxy binary: {}", binary);
      }
    }
    instance.set_enable_car_audiocontrol_proxy(enable_car_audiocontrol_proxy);
    instance.set_virtual_tuner_server_port(7000 + num - 1);

    uint8_t ethernet_mac[6] = {};
    uint8_t mobile_mac[6] = {};
    uint8_t wifi_mac[6] = {};
    uint8_t adb_mac[6] = {};
    uint8_t ethernet_ipv6[16] = {};
    GenerateEthMacForInstance(num - 1, ethernet_mac);
    GenerateMobileMacForInstance(num - 1, mobile_mac);
    GenerateWifiMacForInstance(num - 1, wifi_mac);
    GenerateAdbMacForInstance(num - 1, adb_mac);
    GenerateCorrespondingIpv6ForMac(ethernet_mac, ethernet_ipv6);

    instance.set_ethernet_mac(MacAddressToString(ethernet_mac));
    instance.set_mobile_mac(MacAddressToString(mobile_mac));
    instance.set_wifi_mac(MacAddressToString(wifi_mac));
    instance.set_adb_mac(MacAddressToString(adb_mac));
    instance.set_ethernet_ipv6(Ipv6ToString(ethernet_ipv6));

    instance.set_tombstone_receiver_port(calc_vsock_port(6600));
    instance.set_audiocontrol_server_port(
        9410); /* OK to use the same port number across instances */
    if (guest_configs[instance_index].lights_server_enabled) {
      instance.set_lights_server_port(calc_vsock_port(6900));
    }

    // gpu related settings
    instance.set_has_vulkan_gfxstream_apex(
        guest_configs[instance_index].has_vulkan_gfxstream_apex);
    instance.set_has_vulkan_lavapipe_apex(
        guest_configs[instance_index].has_vulkan_lavapipe_apex);
    instance.set_has_vulkan_swiftshader_apex(
        guest_configs[instance_index].has_vulkan_swiftshader_apex);
    instance.set_has_vulkan_venus_apex(
        guest_configs[instance_index].has_vulkan_venus_apex);

    const GpuMode gpu_mode = CF_EXPECT(
        SelectGpuMode(gpu_mode_values.ForIndex(instance_index),
                      vm_manager_flag.Mode(), guest_configs[instance_index],
                      gpu_context_types_values.ForIndex(instance_index),
                      graphics_availability));
    instance.set_gpu_mode(gpu_mode);

#ifdef __APPLE__
    instance.set_enable_gpu_vhost_user(false);
#else
    const GraphicsSettings graphics_settings = CF_EXPECT(GetGraphicsSettings(
        gpu_mode, gpu_vhost_user_mode_vec[instance_index],
        vm_manager_flag.Mode(), graphics_availability,
        guest_configs[instance_index], guest_hwui_renderer_vec[instance_index],
        guest_renderer_preload_vec[instance_index],
        gpu_renderer_features_vec[instance_index]));
    instance.set_enable_gpu_vhost_user(graphics_settings.enable_gpu_vhost_user);
    instance.set_enable_gpu_external_blob(
        graphics_settings.enable_gpu_external_blob);
    instance.set_enable_gpu_system_blob(
        graphics_settings.enable_gpu_system_blob);
    instance.set_gpu_angle_feature_overrides_enabled(
        graphics_settings.angle_feature_overrides_enabled);
    instance.set_gpu_angle_feature_overrides_disabled(
        graphics_settings.angle_feature_overrides_disabled);
    instance.set_guest_hwui_renderer(graphics_settings.hwui_renderer);
    instance.set_guest_renderer_preload(
        graphics_settings.guest_renderer_preload);
    instance.set_gpu_gfxstream_transport(graphics_settings.gfxstream_transport);
    if (!graphics_settings.gfxstream_features_string.empty()) {
      instance.set_gpu_renderer_features(
          graphics_settings.gfxstream_features_string);
    }
#endif
    calculated_gpu_mode_vec[instance_index] = gpu_mode;

    instance.set_restart_subprocesses(
        restart_subprocesses_values.ForIndex(instance_index));
    instance.set_gpu_capture_binary(gpu_capture_binary_vec[instance_index]);
    if (!gpu_capture_binary_vec[instance_index].empty()) {
      CF_EXPECT(gpu_mode == GpuMode::Gfxstream ||
                    gpu_mode == GpuMode::GfxstreamGuestAngle,
                "GPU capture only supported with --gpu_mode=gfxstream");

      // GPU capture runs in a detached mode where the "launcher" process
      // intentionally exits immediately.
      CF_EXPECT(!restart_subprocesses_values.ForIndex(instance_index),
                "GPU capture only supported with --norestart_subprocesses");
    }

    instance.set_hwcomposer(hwcomposer_vec[instance_index]);
    if (hwcomposer_vec[instance_index] == kHwComposerAuto) {
      if (gpu_mode == GpuMode::Venus) {
        instance.set_hwcomposer(kHwComposerDrm);
      } else if (gpu_mode == GpuMode::None) {
        instance.set_hwcomposer(kHwComposerNone);
      } else {
        instance.set_hwcomposer(kHwComposerRanchu);
      }
    }

    instance.set_enable_gpu_udmabuf(enable_gpu_udmabuf_vec[instance_index]);

    instance.set_gpu_context_types(
        gpu_context_types_values.ForIndex(instance_index));
    instance.set_guest_vulkan_driver(guest_vulkan_driver_vec[instance_index]);

    instance.set_guest_uses_bgra_framebuffers(
        guest_configs[instance_index].supports_bgra_framebuffers);
    instance.set_guest_supports_cross_domain_sharable_query_ring(
        guest_configs[instance_index]
            .cross_domain_sharable_query_ring_supported);

    if (!frames_socket_path_vec[instance_index].empty()) {
      instance.set_frames_socket_path(frames_socket_path_vec[instance_index]);
    } else {
      instance.set_frames_socket_path(
          const_instance.PerInstanceInternalUdsPath("frames.sock"));
    }

    // 1. Keep original code order
    // SetCommandLineOptionWithMode("enable_sandbox") then set_enable_sandbox
    // later.
    // 2. SetCommandLineOptionWithMode condition: if gpu_mode or console,
    // then SetCommandLineOptionWithMode false as original code did,
    // otherwise keep default enable_sandbox value.
    // 3. Sepolicy rules need to be updated to support gpu mode. Temporarily
    // disable auto-enabling sandbox when gpu is enabled for gfxstream
    // (b/152323505). This doesn't affect Venus, which can support full
    // sandboxing.
    default_enable_sandbox += comma_str;
    default_enable_virtiofs += comma_str;
    if (gpu_mode != GpuMode::GuestSwiftshader && gpu_mode != GpuMode::Venus) {
      // original code, just moved to each instance setting block
      default_enable_sandbox += "false";
      default_enable_virtiofs += "false";
    } else {
      default_enable_sandbox += fmt::format(
          "{}", static_cast<bool>(enable_sandbox_vec[instance_index]));
      default_enable_virtiofs += fmt::format(
          "{}", static_cast<bool>(enable_virtiofs_vec[instance_index]));
    }
    comma_str = ",";

    CF_EXPECT(vmm->ConfigureGraphics(const_instance));

    // end of gpu related settings

    instance.set_gnss_grpc_proxy_server_port(7200 + num - 1);
    instance.set_gnss_file_path(gnss_file_paths[instance_index]);
    instance.set_fixed_location_file_path(
        fixed_location_file_paths[instance_index]);

    std::vector<std::string> virtual_disk_paths;

    // Gem5 already uses CoW wrappers around disk images
    if (FLAGS_use_overlay && !VmManagerIsGem5(vm_manager_flag)) {
      auto path = const_instance.PerInstancePath("overlay.img");
      virtual_disk_paths.push_back(path);
    } else {
      virtual_disk_paths.push_back(const_instance.os_composite_disk_path());
    }

    bool persistent_disk = !VmManagerIsGem5(vm_manager_flag);
    if (persistent_disk) {
#ifdef __APPLE__
      const std::string persistent_composite_img_base =
          "persistent_composite.img";
#else
      const std::string persistent_composite_img_base =
          VmManagerIsQemu(tmp_config_obj) ? "persistent_composite_overlay.img"
                                          : "persistent_composite.img";
#endif
      auto path =
          const_instance.PerInstancePath(persistent_composite_img_base.data());
      virtual_disk_paths.push_back(path);
    }

    const bool sdcard = ResolveGuestConfigFlag(
        applied_args, "use_sdcard", instance_index,
        use_sdcard_values.IsDefaultForIndex(instance_index),
        use_sdcard_values.ForIndex(instance_index),
        guest_configs[instance_index].use_sdcard);
    instance.set_use_sdcard(sdcard);
    if (sdcard) {
      if (VmManagerIsQemu(tmp_config_obj) &&
          !const_instance.vhost_user_block()) {
        virtual_disk_paths.push_back(const_instance.sdcard_overlay_path());
      } else {
        virtual_disk_paths.push_back(const_instance.sdcard_path());
      }
    }

    instance.set_virtual_disk_paths(virtual_disk_paths);

    // We'd like to set mac prefix to be 5554, 5555, 5556, ... in normal cases.
    // When --base_instance_num=3, this might be 5556, 5557, 5558, ... (skipping
    // first two)
    instance.set_wifi_mac_prefix(5554 + (num - 1));

    // streaming, webrtc setup
    instance.set_webrtc_assets_dir(webrtc_assets_dir_vec[instance_index]);

    std::pair<uint16_t, uint16_t> tcp_range =
        CF_EXPECT(ParsePortRange(tcp_port_range_vec[instance_index]));
    instance.set_webrtc_tcp_port_range(tcp_range);

    std::pair<uint16_t, uint16_t> udp_range =
        CF_EXPECT(ParsePortRange(udp_port_range_vec[instance_index]));
    instance.set_webrtc_udp_port_range(udp_range);

    const int frame_repeat_interval_ms =
        webrtc_frame_repeat_interval_ms_vec[instance_index];
    CF_EXPECTF(frame_repeat_interval_ms > 0,
               "--webrtc_frame_repeat_interval_ms must be positive, got {}",
               frame_repeat_interval_ms);
    instance.set_webrtc_frame_repeat_interval_ms(frame_repeat_interval_ms);

    // end of streaming, webrtc setup

    CF_EXPECT(Contains(num_to_webrtc_device_id_flag_map, num),
              "Error in looking up num to webrtc_device_id_flag_map");
    instance.set_webrtc_device_id(num_to_webrtc_device_id_flag_map[num]);

    auto port = 8443 + num - 1;
    // Change the signaling server port for all instances
    tmp_config_obj.set_sig_server_proxy_port(port);
    instance.set_start_netsim(is_first_instance && is_any_netsim);

    instance.set_start_rootcanal(false);

    instance.set_start_casimir(is_first_instance && any_not_netsim_nfc &&
                               FLAGS_casimir_instance_num <= 0);

    instance.set_start_pica(is_first_instance && any_not_netsim_uwb &&
                            FLAGS_pica_instance_num <= 0);

    // TODO(b/288987294) Remove this when separating environment is done
    bool instance_start_wmediumd = is_first_instance && start_wmediumd;
    instance.set_start_wmediumd_instance(instance_start_wmediumd);

    if (!FLAGS_ap_rootfs_image.empty() && !FLAGS_ap_kernel_image.empty() &&
        const_instance.start_wmediumd_instance()) {
      // TODO(264537774): Ubuntu grub modules / grub monoliths cannot be used to
      // boot 64 bit kernel using 32 bit u-boot / grub. Enable this code back
      // after making sure it works across all popular environments if
      // (CanGenerateGrubEsp(guest_configs[0].target_arch)) {
      //   instance.set_ap_boot_flow(APBootFlow::Grub);
      // } else {
      //   instance.set_ap_boot_flow(APBootFlow::LegacyDirect);
      // }
      instance.set_ap_boot_flow(APBootFlow::LegacyDirect);
    } else {
      instance.set_ap_boot_flow(APBootFlow::None);
    }

    is_first_instance = false;

    // instance.modem_simulator_ports := "" or "[port,]*port"
    if (modem_simulator_count_vec[instance_index] > 0) {
      std::stringstream modem_ports;
      for (auto index{0}; index < modem_simulator_count_vec[instance_index] - 1;
           index++) {
        auto port = 9600 +
                    (modem_simulator_count_vec[instance_index] * (num - 1)) +
                    index;
        modem_ports << calc_vsock_port(port) << ",";
      }
      auto port = 9600 +
                  (modem_simulator_count_vec[instance_index] * (num - 1)) +
                  modem_simulator_count_vec[instance_index] - 1;
      modem_ports << calc_vsock_port(port);
      instance.set_modem_simulator_ports(modem_ports.str());
    } else {
      instance.set_modem_simulator_ports("");
    }

    instance.set_mcu(CF_EXPECT(mcu_config_paths.JsonForIndex(instance_index)));

    if (!vcpu_config_vec[instance_index].empty()) {
      auto vcpu_cfg_path = vcpu_config_vec[instance_index];
      CF_EXPECT(FileExists(vcpu_cfg_path), "vCPU config file does not exist");
      instance.set_vcpu_config_path(AbsolutePath(vcpu_cfg_path));
    }

    if (!guest_configs[instance_index].ti50_emulator.empty()) {
      auto ti50_emulator =
          DefaultHostArtifactsPath(guest_configs[instance_index].ti50_emulator);
      CF_EXPECT(FileExists(ti50_emulator),
                "ti50 emulator binary does not exist");
      instance.set_ti50_emulator(ti50_emulator);
    }

    instance.set_enable_tap_devices(enable_tap_devices_vec[instance_index]);

    if (instance_index < all_media_configs.size()) {
      instance.set_media_configs(all_media_configs[instance_index]);
    } else {
      instance.set_media_configs({});
    }

    instance_index++;
  }  // end of num_instances loop

  std::vector<std::string> names;
  names.reserve(tmp_config_obj.Instances().size());
  for (const auto& instance : tmp_config_obj.Instances()) {
    names.emplace_back(instance.instance_name());
  }
  tmp_config_obj.set_instance_names(names);

  // keep legacy values for acloud or other related tools (b/262284453)
  tmp_config_obj.set_crosvm_binary(crosvm_binary_vec[0]);

  // Keep the original code here to set enable_sandbox commandline flag value
  SetCommandLineOptionWithMode("enable_sandbox", default_enable_sandbox.c_str(),
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);

  // Set virtiofs to match enable_sandbox as it did before adding
  // enable_virtiofs flag.
  SetCommandLineOptionWithMode("enable_virtiofs",
                               default_enable_sandbox.c_str(),
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);

  // After SetCommandLineOptionWithMode,
  // default flag values changed, need recalculate name_to_default_value
  name_to_default_value = CurrentFlagsToDefaultValue();
  // After last SetCommandLineOptionWithMode, we could set these special flags
  enable_sandbox_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_sandbox));
  enable_virtiofs_vec = CF_EXPECT(GET_FLAG_BOOL_VALUE(enable_virtiofs));

  instance_index = 0;
  for (const auto& num : instance_nums) {
    auto instance = tmp_config_obj.ForInstance(num);
    instance.set_enable_sandbox(enable_sandbox_vec[instance_index]);
    instance.set_enable_virtiofs(enable_virtiofs_vec[instance_index]);
    instance_index++;
  }

  const auto& environment_specific =
      (static_cast<const CuttlefishConfig&>(tmp_config_obj))
          .ForEnvironment(environment_name);
  CF_EXPECT(CheckSnapshotCompatible(FLAGS_snapshot_compatible &&
                                        VmManagerIsCrosvm(tmp_config_obj) &&
                                        instance_nums.size() == 1,
                                    calculated_gpu_mode_vec),
            "The set of flags is incompatible with snapshot");

  AndroidEfiLoaderFlag efi_loader =
      AndroidEfiLoaderFlag::FromGlobalGflags(system_image_dir, vm_manager_flag);

  BootloaderFlag bootloader = CF_EXPECT(BootloaderFlag::FromGlobalGflags(
      fetcher_configs, guest_configs, system_image_dir, vm_manager_flag));

  CF_EXPECT(DiskImageFlagsVectorization(
      tmp_config_obj, fetcher_configs, efi_loader, boot_image, bootloader,
      initramfs_path, kernel_path, super_image, system_image_dir,
      vendor_boot_image));

  return tmp_config_obj;
}

Result<void> SetDefaultFlagsForCrosvm(
    const SystemImageDirFlag& system_image_dir,
    const std::vector<GuestConfig>& guest_configs,
    std::map<std::string, std::string>& name_to_default_value) {
  auto instance_nums =
      CF_EXPECT(InstanceNumsCalculator().FromGlobalGflags().Calculate());

  std::set<Arch> supported_archs{Arch::X86_64};
  bool default_enable_sandbox =
      supported_archs.find(HostArch()) != supported_archs.end() &&
      EnsureDirectoryExists(kCrosvmVarEmptyDir).has_value() &&
      CF_EXPECT(IsDirectoryEmpty(kCrosvmVarEmptyDir)) &&
      !IsRunningInContainer();

  std::string default_enable_sandbox_str = "";
  for (int instance_index = 0; instance_index < instance_nums.size();
       instance_index++) {
    if (instance_index > 0) {
      default_enable_sandbox_str += ",";
    }
    default_enable_sandbox_str += fmt::format("{}", default_enable_sandbox);
  }
  // This is the 1st place to set "enable_sandbox" flag value
  SetCommandLineOptionWithMode("enable_sandbox",
                               default_enable_sandbox_str.c_str(),
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);
  SetCommandLineOptionWithMode("enable_virtiofs",
                               default_enable_sandbox_str.c_str(),
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);
  return {};
}

void SetDefaultFlagsForGem5() {
  // TODO: Add support for gem5 gpu models
  SetCommandLineOptionWithMode("gpu_mode",
                               GpuModeString(GpuMode::GuestSwiftshader).c_str(),
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);

  SetCommandLineOptionWithMode("cpus", "1",
                               google::FlagSettingMode::SET_FLAGS_DEFAULT);
}

void SetDefaultFlagsForOpenwrt(Arch target_arch) {
  if (target_arch == Arch::X86_64) {
    SetCommandLineOptionWithMode(
        "ap_kernel_image",
        DefaultHostArtifactsPath("etc/openwrt/images/openwrt_kernel_x86_64")
            .c_str(),
        google::FlagSettingMode::SET_FLAGS_DEFAULT);
    SetCommandLineOptionWithMode(
        "ap_rootfs_image",
        DefaultHostArtifactsPath("etc/openwrt/images/openwrt_rootfs_x86_64")
            .c_str(),
        google::FlagSettingMode::SET_FLAGS_DEFAULT);
  } else if (target_arch == Arch::Arm64) {
    SetCommandLineOptionWithMode(
        "ap_kernel_image",
        DefaultHostArtifactsPath("etc/openwrt/images/openwrt_kernel_aarch64")
            .c_str(),
        google::FlagSettingMode::SET_FLAGS_DEFAULT);
    SetCommandLineOptionWithMode(
        "ap_rootfs_image",
        DefaultHostArtifactsPath("etc/openwrt/images/openwrt_rootfs_aarch64")
            .c_str(),
        google::FlagSettingMode::SET_FLAGS_DEFAULT);
  }
}

Result<void> SetFlagDefaultsForVmm(
    const std::vector<GuestConfig>& guest_configs,
    const SystemImageDirFlag& system_image_dir,
    const VmManagerFlag& vm_manager_flag) {
  // get flag default values and store into map
  auto name_to_default_value = CurrentFlagsToDefaultValue();

  switch (vm_manager_flag.Mode()) {
    case VmmMode::kQemu:
      break;
    case VmmMode::kCrosvm:
      CF_EXPECT(SetDefaultFlagsForCrosvm(system_image_dir, guest_configs,
                                         name_to_default_value));
      break;
    case VmmMode::kGem5:
      CF_EXPECT_EQ(guest_configs[0].target_arch, Arch::Arm64,
                   "Gem5 only supports ARM64");
      SetDefaultFlagsForGem5();
      break;
    case VmmMode::kUnknown:
      return CF_ERR("Unknown VM manager");
  }

  SetDefaultFlagsForOpenwrt(guest_configs[0].target_arch);

  // Set the env variable to empty (in case the caller passed a value for it).
  unsetenv(kCuttlefishConfigEnvVarName);

  return {};
}

Result<Defaults> GetFlagDefaultsFromConfig() {
  if (!FileExists(kDefaultsFilePath)) {
    LOG(INFO) << "SetFlagDefaultsFromConfig: No flag defaults to override.";
    return {};
  }

  return CF_EXPECT(Defaults::FromFile(kDefaultsFilePath));
}

std::string GetConfigFilePath(const CuttlefishConfig& config) {
  return config.AssemblyPath("cuttlefish_config.json");
}

}  // namespace cuttlefish
