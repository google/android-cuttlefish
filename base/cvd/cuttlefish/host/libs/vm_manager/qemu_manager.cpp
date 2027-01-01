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

#include "cuttlefish/host/libs/vm_manager/qemu_manager.h"

#include <stdint.h>
#include <string.h>
#include <sys/types.h>  // IWYU pragma: keep
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "fmt/format.h"
#include "vulkan/vulkan.h"  // IWYU pragma: keep

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/common/libs/utils/known_paths.h"
#include "cuttlefish/common/libs/utils/wait_for_unix_socket.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config_paths.h"
#include "cuttlefish/host/libs/config/external_network_mode.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/mte.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/configure_multiple_boot_devices.h"
#include "cuttlefish/host/libs/vm_manager/vhost_user_block.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/posix/remove_file_if_exists.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

// This is the QEMU default, but set it explicitly just in case it
// changes upstream
static const int kMaxSerialPorts = 31;

namespace cuttlefish {
namespace vm_manager {
namespace {

std::string GetMonitorPath(const CuttlefishConfig& config) {
  return config.ForDefaultInstance().PerInstanceInternalUdsPath(
      "qemu_monitor.sock");
}

StopperResult Stop() {
  auto config = CuttlefishConfig::Get();
  auto monitor_path = GetMonitorPath(*config);
  auto monitor_sock =
      SharedFD::SocketLocalClient(monitor_path.c_str(), false, SOCK_STREAM);

  if (!monitor_sock->IsOpen()) {
    LOG(ERROR) << "The connection to qemu is closed, is it still running?";
    return StopperResult::kFailure;
  }
  char msg[] = "{\"execute\":\"qmp_capabilities\"}{\"execute\":\"quit\"}";
  ssize_t len = sizeof(msg) - 1;  // NOLINT(misc-include-cleaner)
  while (len > 0) {
    Result<uint64_t> tmp = monitor_sock->Write(msg, len);
    if (!tmp.has_value()) {
      LOG(ERROR) << "Error writing to socket: " << monitor_sock->StrError();
      return StopperResult::kFailure;
    }
    len -= *tmp;
  }
  // Log the reply
  char buff[1000];
  while ((len = monitor_sock->Read(buff, sizeof(buff) - 1).value_or(0)) > 0) {
    buff[len] = '\0';
    LOG(INFO) << "From qemu monitor: " << buff;
  }

  return StopperResult::kSuccess;
}

Result<std::pair<int, int>> GetQemuVersion(const std::string& qemu_binary) {
  Command qemu_version_cmd(qemu_binary);
  qemu_version_cmd.AddParameter("-version");

  std::string qemu_version_output =
      CF_EXPECT(RunAndCaptureStdout(std::move(qemu_version_cmd)));

  // Snip around the extra text we don't care about
  qemu_version_output.erase(0, std::string("QEMU emulator version ").length());
  auto space_pos = qemu_version_output.find(" ", 0);
  if (space_pos != std::string::npos) {
    qemu_version_output.resize(space_pos);
  }

  std::vector<std::string> qemu_version_bits =
      absl::StrSplit(qemu_version_output, '.');
  return {{std::stoi(qemu_version_bits[0]), std::stoi(qemu_version_bits[1])}};
}

bool QemuSupportsHelpToken(const std::string& qemu_binary, std::string_view opt,
                           std::string_view arg, std::string_view token) {
  Command cmd(qemu_binary);
  cmd.AddParameter("-machine").AddParameter("none");
  cmd.AddParameter(opt).AddParameter(arg);
  Result<std::string> out = RunAndCaptureStdout(std::move(cmd));
  return out.has_value() && out->find(token) != std::string::npos;
}

}  // namespace

QemuManager::QemuManager(Arch arch) : arch_(arch) {}

bool QemuManager::IsSupported() { return true; }

Result<std::unordered_map<std::string, std::string>>
QemuManager::ConfigureGraphics(
    const CuttlefishConfig::InstanceSpecific& instance) {
  // Override the default HAL search paths in all cases. We do this because
  // the HAL search path allows for fallbacks, and fallbacks in conjunction
  // with properties lead to non-deterministic behavior while loading the
  // HALs.

  std::unordered_map<std::string, std::string> bootconfig_args;
  const GpuMode gpu_mode = instance.gpu_mode();
  if (gpu_mode == GpuMode::GuestLavapipe) {
    bootconfig_args = {
        // NOLINTNEXTLINE(misc-include-cleaner): "vulkan/vulkan.h"
        {"androidboot.cpuvulkan.version", std::to_string(VK_API_VERSION_1_4)},
        {"androidboot.hardware.gralloc", "minigbm"},
        {"androidboot.hardware.hwcomposer", instance.hwcomposer()},
        {"androidboot.hardware.hwcomposer.mode", "client"},
        {"androidboot.hardware.egl", "angle"},
        {"androidboot.hardware.vulkan", "lvp"},
        // OpenGL ES 3.1
        {"androidboot.opengles.version", "196609"},
    };
  } else if (gpu_mode == GpuMode::GuestSwiftshader) {
    bootconfig_args = {
        // NOLINTNEXTLINE(misc-include-cleaner): "vulkan/vulkan.h"
        {"androidboot.cpuvulkan.version", std::to_string(VK_API_VERSION_1_2)},
        {"androidboot.hardware.gralloc", "minigbm"},
        {"androidboot.hardware.hwcomposer", instance.hwcomposer()},
        {"androidboot.hardware.hwcomposer.display_finder_mode", "drm"},
        {"androidboot.hardware.hwcomposer.display_framebuffer_format",
         instance.guest_uses_bgra_framebuffers() ? "bgra" : "rgba"},
        {"androidboot.hardware.egl", "angle"},
        {"androidboot.hardware.vulkan", "pastel"},
        // OpenGL ES 3.1
        {"androidboot.opengles.version", "196609"},
    };
  } else if (IsGfxstreamMode(gpu_mode)) {
    const std::string gles_impl =
        IsGfxstreamGuestAngleMode(gpu_mode) ? "angle" : "emulation";
    const std::string gltransport =
        (instance.guest_android_version() == "11.0.0") ? "virtio-gpu-pipe"
                                                       : "virtio-gpu-asg";
    bootconfig_args = {
        {"androidboot.cpuvulkan.version", "0"},
        {"androidboot.hardware.gralloc", "minigbm"},
        {"androidboot.hardware.hwcomposer", instance.hwcomposer()},
        {"androidboot.hardware.hwcomposer.display_finder_mode", "drm"},
        {"androidboot.hardware.hwcomposer.display_framebuffer_format",
         instance.guest_uses_bgra_framebuffers() ? "bgra" : "rgba"},
        {"androidboot.hardware.egl", gles_impl},
        {"androidboot.hardware.vulkan", "ranchu"},
        {"androidboot.hardware.gltransport", gltransport},
        {"androidboot.opengles.version", "196609"},  // OpenGL ES 3.1
    };
  } else if (gpu_mode == GpuMode::None) {
    return {};
  } else {
    return CF_ERR("Unhandled GPU mode: " << GpuModeString(gpu_mode));
  }

  if (!instance.gpu_angle_feature_overrides_enabled().empty()) {
    bootconfig_args["androidboot.hardware.angle_feature_overrides_enabled"] =
        instance.gpu_angle_feature_overrides_enabled();
  }
  if (!instance.gpu_angle_feature_overrides_disabled().empty()) {
    bootconfig_args["androidboot.hardware.angle_feature_overrides_disabled"] =
        instance.gpu_angle_feature_overrides_disabled();
  }

  return bootconfig_args;
}

Result<std::unordered_map<std::string, std::string>>
QemuManager::ConfigureBootDevices(
    const CuttlefishConfig::InstanceSpecific& instance) {
  const int num_disks = instance.virtual_disk_paths().size();
  const int num_gpu = instance.hwcomposer() != kHwComposerNone;
  switch (arch_) {
    case Arch::Arm:
      return {{{"androidboot.boot_devices", "3f000000.pcie"}}};
    case Arch::Arm64:
#ifdef __APPLE__
      return {{{"androidboot.boot_devices", "3f000000.pcie"}}};
#else
      return {{{"androidboot.boot_devices", "4010000000.pcie"}}};
#endif
    case Arch::RiscV64:
      return {{{"androidboot.boot_devices", "soc/30000000.pci"}}};
    case Arch::X86:
    case Arch::X86_64: {
      // QEMU has additional PCI devices for an ISA bridge and PIIX4
      // virtio_gpu precedes the first console or disk
      // TODO(schuffelen): Simplify this logic when crosvm uses multiport
      int disk_pci_offset = 3 + num_gpu + VmManager::kMaxDisks - num_disks;
      return ConfigureMultipleBootDevices(
          "pci0000:00/0000:00:", disk_pci_offset, num_disks);
    }
  }
}

Result<std::vector<MonitorCommand>> QemuManager::StartCommands(
    const CuttlefishConfig& config, const AdbConfig& adb_config,
    std::vector<VmmDependencyCommand*>& dependency_commands) {
  std::vector<MonitorCommand> commands;
  auto instance = config.ForDefaultInstance();
  const bool adb_over_nic =
      instance.external_network_mode() == ExternalNetworkMode::kSlirp &&
      adb_config.Modes().count(AdbMode::Tcp) > 0;
  std::string qemu_binary = instance.qemu_binary_dir();
  bool arm32_on_aarch64 = false;
  switch (arch_) {
    case Arch::Arm:
      if (FileExists(qemu_binary + "/qemu-system-arm")) {
        qemu_binary += "/qemu-system-arm";
      } else {
        qemu_binary += "/qemu-system-aarch64";
        arm32_on_aarch64 = true;
      }
      break;
    case Arch::Arm64:
      qemu_binary += "/qemu-system-aarch64";
      break;
    case Arch::RiscV64:
      qemu_binary += "/qemu-system-riscv64";
      break;
    case Arch::X86:
      qemu_binary += "/qemu-system-i386";
      break;
    case Arch::X86_64:
      qemu_binary += "/qemu-system-x86_64";
      break;
  }

  auto qemu_version = CF_EXPECT(GetQemuVersion(qemu_binary));
  Command qemu_cmd(qemu_binary, KillSubprocessFallback(Stop));

  qemu_cmd.AddPrerequisite([&dependency_commands]() -> Result<void> {
    for (auto dependencyCommand : dependency_commands) {
      if (!dependencyCommand->Enabled()) {
        continue;
      }
      CF_EXPECT(dependencyCommand->WaitForAvailability());
    }

    return {};
  });

  int hvc_num = 0;
  int serial_num = 0;
  auto add_hvc_sink = [&qemu_cmd, &hvc_num]() {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("null,id=hvc", hvc_num);
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("virtconsole,bus=virtio-serial.0,chardev=hvc",
                          hvc_num);
    hvc_num++;
  };
  auto add_serial_sink = [&qemu_cmd, &serial_num]() {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("null,id=serial", serial_num);
    qemu_cmd.AddParameter("-serial");
    qemu_cmd.AddParameter("chardev:serial", serial_num);
    serial_num++;
  };
  auto add_serial_console_ro = [&qemu_cmd,
                                &serial_num](const std::string& output) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("file,id=serial", serial_num, ",path=", output,
                          ",append=on");
    qemu_cmd.AddParameter("-serial");
    qemu_cmd.AddParameter("chardev:serial", serial_num);
    serial_num++;
  };
  auto add_serial_console = [&qemu_cmd,
                             &serial_num](const std::string& prefix) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("pipe,id=serial", serial_num, ",path=", prefix);
    qemu_cmd.AddParameter("-serial");
    qemu_cmd.AddParameter("chardev:serial", serial_num);
    serial_num++;
  };
  auto add_hvc_ro = [&qemu_cmd, &hvc_num](const std::string& output) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("file,id=hvc", hvc_num, ",path=", output,
                          ",append=on");
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("virtconsole,bus=virtio-serial.0,chardev=hvc",
                          hvc_num);
    hvc_num++;
  };
  auto add_hvc = [&qemu_cmd, &hvc_num](const std::string& prefix) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("pipe,id=hvc", hvc_num, ",path=", prefix);
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("virtconsole,bus=virtio-serial.0,chardev=hvc",
                          hvc_num);
    hvc_num++;
  };
  auto add_vport = [&qemu_cmd](const std::string& prefix,
                               const std::string& name) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("pipe,id=vport_", name, ",path=", prefix);
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter(
        "virtserialport,bus=virtio-console-multiport.0,chardev=vport_", name,
        ",name=", name);
  };
  auto add_hvc_serial = [&qemu_cmd, &hvc_num](const std::string& prefix) {
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("serial,id=hvc", hvc_num, ",path=", prefix);
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("virtconsole,bus=virtio-serial.0,chardev=hvc",
                          hvc_num);
    hvc_num++;
  };

  bool is_arm = arch_ == Arch::Arm || arch_ == Arch::Arm64;
  bool is_x86 = arch_ == Arch::X86 || arch_ == Arch::X86_64;
  bool is_riscv64 = arch_ == Arch::RiscV64;

  auto access_kregistry_size_bytes = 0;
  const std::string access_kregistry = AccessKregistryPath(instance);
  if (FileExists(access_kregistry)) {
    access_kregistry_size_bytes = FileSize(access_kregistry);
    CF_EXPECTF((access_kregistry_size_bytes & (1024 * 1024 - 1)) == 0,
               "'{}' file size ({}) not a multiple of 1MB", access_kregistry,
               access_kregistry_size_bytes);
  }

  auto hwcomposer_pmem_size_bytes = 0;
  if (instance.hwcomposer() != kHwComposerNone) {
    const std::string pmem_path = HwcomposerPmemPath(instance);
    if (FileExists(pmem_path)) {
      hwcomposer_pmem_size_bytes = FileSize(pmem_path);
      CF_EXPECTF((hwcomposer_pmem_size_bytes & (1024 * 1024 - 1)) == 0,
                 "'{}' file size ({}) not a multiple of 1MB", pmem_path,
                 hwcomposer_pmem_size_bytes);
    }
  }

  auto pstore_size_bytes = 0;
  if (FileExists(PstorePath(instance))) {
    pstore_size_bytes = FileSize(PstorePath(instance));
    CF_EXPECTF((pstore_size_bytes & (1024 * 1024 - 1)) == 0,
               "{} file size ({}) not a multiple of 1MB", PstorePath(instance),
               pstore_size_bytes);
  }

  const bool arm_pmem_supported =
      is_arm &&
      (access_kregistry_size_bytes > 0 || hwcomposer_pmem_size_bytes > 0) &&
      QemuSupportsHelpToken(qemu_binary, "-device", "help", "virtio-pmem-pci");

  qemu_cmd.AddParameter("-name");
  qemu_cmd.AddParameter("guest=", instance.instance_name(),
                        ",debug-threads=on");

  std::string machine = is_x86 ? "pc,nvdimm=on" : "virt";
  if (arch_ == Arch::Arm) {
    CF_EXPECTF(instance.cpus() <= 8,
               "32-bit ARM QEMU with GICv2 supports at most 8 CPUs, got {}",
               instance.cpus());
    machine += ",gic-version=2";
  } else if (arch_ == Arch::Arm64) {
    machine += ",gic-version=3";
  }
  if (instance.mte() == Mte::kOn) {
    machine += ",mte=on";
  }
  machine += ",usb=off";
#ifdef __linux__
  machine += ",dump-guest-core=off";  // Uses MADV_DONTDUMP; Linux only.
#endif
  machine += ",memory-backend=vm_ram";
  qemu_cmd.AddParameter("-machine");
  qemu_cmd.AddParameter(machine);

  bool uses_host_cpu_flag = false;
  if (IsHostCompatible(arch_)) {
    qemu_cmd.AddParameter("-accel");
    std::string accel = "tcg";
#ifdef __linux__
    accel = "kvm";
    if (!config.kvm_path().empty()) {
      accel += ",device=" + config.kvm_path();
    }
    uses_host_cpu_flag = true;
#elif defined(__APPLE__)
    accel = "hvf";
    uses_host_cpu_flag = true;
#endif
    qemu_cmd.AddParameter(accel);
  }

  // Memory must be backed by a file for vhost-user to work correctly, otherwise
  // qemu doesn't send the memory mappings necessary for the backend to access
  // the virtqueues.
  qemu_cmd.AddParameter("-object");
#ifdef __APPLE__
  /*
   * No vhost-user devices there, and a guest on a shared file mapping
   * is several times slower under HVF.
   */
  qemu_cmd.AddParameter("memory-backend-ram,size=", instance.memory_mb(), "M",
                        ",id=vm_ram");
#else
  qemu_cmd.AddParameter("memory-backend-file,size=", instance.memory_mb(), "M",
                        ",prealloc=on,share=on,mem-path=",
                        instance.PerInstanceInternalPath("qemu.mem"),
                        ",id=vm_ram");
#endif

  qemu_cmd.AddParameter("-m");
  auto pmem_mb = (is_x86 || arm_pmem_supported)
                     ? ((access_kregistry_size_bytes / 1024 / 1024) +
                        (hwcomposer_pmem_size_bytes / 1024 / 1024))
                     : 0;
  auto maxmem = instance.memory_mb() + pmem_mb +
                (is_x86 ? pstore_size_bytes / 1024 / 1024 : 0) +
                (pmem_mb > 0 ? 16 : 0);
  auto slots = is_x86 ? ",slots=2" : "";
  qemu_cmd.AddParameter("size=", instance.memory_mb(), "M", ",maxmem=", maxmem,
                        "M", slots);

  qemu_cmd.AddParameter("-overcommit");
  qemu_cmd.AddParameter("mem-lock=off");

  // Assume SMT is always 2 threads per core, which is how most hardware
  // today is configured, and the way crosvm does it
  qemu_cmd.AddParameter("-smp");
  if (instance.smt()) {
    CF_EXPECT(instance.cpus() % 2 == 0,
              "CPUs must be a multiple of 2 in SMT mode");
    qemu_cmd.AddParameter(instance.cpus(), ",cores=", instance.cpus() / 2,
                          ",threads=2");
  } else {
    qemu_cmd.AddParameter(instance.cpus(), ",cores=", instance.cpus(),
                          ",threads=1");
  }

  qemu_cmd.AddParameter("-uuid");
  qemu_cmd.AddParameter(instance.uuid());

  qemu_cmd.AddParameter("-no-user-config");
  qemu_cmd.AddParameter("-nodefaults");
  qemu_cmd.AddParameter("-no-shutdown");

  qemu_cmd.AddParameter("-rtc");
  qemu_cmd.AddParameter("base=utc");

  qemu_cmd.AddParameter("-boot");
  qemu_cmd.AddParameter("strict=on");

  const std::string monitor_path = GetMonitorPath(config);
  CF_EXPECT(RemoveFileIfExists(monitor_path));
  qemu_cmd.AddParameter("-chardev");
  qemu_cmd.AddParameter("socket,id=charmonitor,path=", monitor_path,
                        ",server=on,wait=off");

  qemu_cmd.AddParameter("-mon");
  qemu_cmd.AddParameter("chardev=charmonitor,id=monitor,mode=control");

  const GpuMode gpu_mode = instance.gpu_mode();
  if ((IsGuestRenderingMode(gpu_mode) && !instance.enable_webrtc()) ||
      IsGfxstreamMode(gpu_mode)) {
    qemu_cmd.AddParameter("-vnc");
    qemu_cmd.AddParameter("127.0.0.1:", instance.qemu_vnc_server_port());
#ifdef __APPLE__
    qemu_cmd.AddParameter("-display");
    qemu_cmd.AddParameter("cocoa");
#endif
  } else {
    qemu_cmd.AddParameter("-display");
    qemu_cmd.AddParameter("none");
  }

  if (instance.hwcomposer() != kHwComposerNone) {
    auto display_configs = instance.display_configs();
    CF_EXPECT(!display_configs.empty());
    auto display_config = display_configs[0];

    qemu_cmd.AddParameter("-device");

    std::string gpu_device;
    if (gpu_mode == GpuMode::GuestSwiftshader || qemu_version.first < 6) {
      gpu_device = "virtio-gpu-pci";
    } else if (gpu_mode == GpuMode::Gfxstream) {
      gpu_device =
          "virtio-gpu-rutabaga,x-gfxstream-gles=on,gfxstream-vulkan=on,"
          "x-gfxstream-composer=on,hostmem=256M";
    } else if (IsGfxstreamGuestAngleMode(gpu_mode)) {
      gpu_device =
          "virtio-gpu-rutabaga,gfxstream-vulkan=on,"
          "x-gfxstream-composer=on,hostmem=256M";

      if (gpu_mode == GpuMode::GfxstreamGuestAngleHostSwiftshader) {
        // See https://github.com/KhronosGroup/Vulkan-Loader.
        const std::string swiftshader_icd_json =
            HostUsrSharePath("vulkan/icd.d/vk_swiftshader_icd.json");
        qemu_cmd.AddEnvironmentVariable("VK_DRIVER_FILES",
                                        swiftshader_icd_json);
        qemu_cmd.AddEnvironmentVariable("VK_ICD_FILENAMES",
                                        swiftshader_icd_json);
      } else if (gpu_mode == GpuMode::GfxstreamGuestAngleHostLavapipe) {
        // See https://github.com/KhronosGroup/Vulkan-Loader.
        const std::string lavapipe_icd_json =
            HostUsrSharePath("vulkan/icd.d/vk_lavapipe_icd.cf.json");
        qemu_cmd.AddEnvironmentVariable("VK_DRIVER_FILES", lavapipe_icd_json);
        qemu_cmd.AddEnvironmentVariable("VK_ICD_FILENAMES", lavapipe_icd_json);
      }
    }

    qemu_cmd.AddParameter(
        gpu_device, ",id=gpu0",
        fmt::format(",addr={:0>2x}.0", VmManager::kGpuPciSlotNum),
        ",xres=", display_config.width, ",yres=", display_config.height);
  }

  if (!instance.console()) {
    // In kgdb mode, earlycon is an interactive console, and so early
    // dmesg will go there instead of the kernel.log. On QEMU, we do this
    // bit of logic up before the hvc console is set up, so the command line
    // flags appear in the right order and "append=on" does the right thing
    if (instance.enable_kernel_log() &&
        (instance.kgdb() || instance.use_bootloader())) {
      add_serial_console_ro(KernelLogPipeName(instance));
    }
  }

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("virtio-serial-pci-non-transitional,max_ports=",
                        kMaxSerialPorts, ",id=virtio-serial");

  // /dev/hvc0 = kernel console
  // If kernel log is enabled, the virtio-console port will be specified as
  // a true console for Linux, and kernel messages will be printed there.
  // Otherwise, the port will still be set up for bootloader and userspace
  // messages, but the kernel will not print anything here. This keeps our
  // kernel log event features working. If an alternative "earlycon" boot
  // console is configured above on a legacy serial port, it will control
  // the main log until the virtio-console takes over.
  // (Note that QEMU does not automatically generate console= parameters for
  //  the bootloader/kernel cmdline, so the control of whether this pipe is
  //  actually managed by the kernel as a console is handled elsewhere.)
  add_hvc_ro(KernelLogPipeName(instance));

  // /dev/hvc1 = serial console
  if (instance.console()) {
    if (instance.kgdb() || instance.use_bootloader()) {
      add_serial_console(ConsolePipePrefix(instance));

      // In kgdb mode, we have the interactive console on ttyS0 (both Android's
      // console and kdb), so we can disable the virtio-console port usually
      // allocated to Android's serial console, and redirect it to a sink. This
      // ensures that that the PCI device assignments (and thus sepolicy) don't
      // have to change
      add_hvc_sink();
    } else {
      add_serial_sink();
      add_hvc(ConsolePipePrefix(instance));
    }
  } else {
    if (instance.kgdb() || instance.use_bootloader()) {
      // The add_serial_console_ro() call above was applied by the time we reach
      // this code, so we don't need another add_serial_*() call
    }

    // as above, create a fake virtio-console 'sink' port when the serial
    // console is disabled, so the PCI device ID assignments don't move
    // around
    add_hvc_sink();
  }

  // /dev/hvc2 = serial logging
  // Serial port for logcat, redirected to a pipe
  add_hvc_ro(LogcatPipeName(instance));

  // /dev/hvc3 = keymaster (C++ implementation)
  add_hvc(instance.PerInstanceInternalPath("keymaster_fifo_vm"));
  // /dev/hvc4 = gatekeeper
  add_hvc(instance.PerInstanceInternalPath("gatekeeper_fifo_vm"));
  const config::MultiportConsoles multiport_consoles =
      instance.multiport_consoles();

  // /dev/hvc5 = bt
  if (instance.has_bluetooth() && multiport_consoles.bluetooth().empty()) {
    add_hvc(instance.PerInstanceInternalPath("bt_fifo_vm"));
  } else {
    add_hvc_sink();
  }

  // /dev/hvc6 = gnss
  // /dev/hvc7 = location
  if (instance.enable_gnss_grpc_proxy()) {
    add_hvc(instance.PerInstanceInternalPath("gnsshvc_fifo_vm"));
    add_hvc(instance.PerInstanceInternalPath("locationhvc_fifo_vm"));
  } else {
    for (auto i = 0; i < 2; i++) {
      add_hvc_sink();
    }
  }

  // /dev/hvc8 = confirmationui
  // The host no longer implements confirmation UI. Keep the port as a sink so
  // guests with the HAL can still open it and later PCI IDs do not move.
  add_hvc_sink();

  // /dev/hvc9 = uwb
  if (config.enable_host_uwb() && multiport_consoles.uwb().empty()) {
    add_hvc(instance.PerInstanceInternalPath("uwb_fifo_vm"));
  } else {
    add_hvc_sink();
  }

  // /dev/hvc10 = oemlock
  add_hvc(instance.PerInstanceInternalPath("oemlock_fifo_vm"));

  // /dev/hvc11 = keymint (Rust implementation)
  add_hvc(instance.PerInstanceInternalPath("keymint_fifo_vm"));

  // /dev/hvc12 = nfc
  if (config.enable_host_nfc() && multiport_consoles.nfc().empty()) {
    add_hvc(instance.PerInstanceInternalPath("nfc_fifo_vm"));
  } else {
    add_hvc_sink();
  }

  // /dev/hvc13 = Weaver
  add_hvc(instance.PerInstanceInternalPath("weaver_fifo_vm"));

  // /dev/hvc14 = MCU CONTROL
  if (instance.mcu()["control"]["type"].asString() == "serial") {
    auto path = instance.PerInstanceInternalPath("mcu");
    path += "/" + instance.mcu()["control"]["path"].asString();
    add_hvc_serial(path);
  } else {
    add_hvc_sink();
  }

  // /dev/hvc15 = MCU UART
  if (instance.mcu()["uart0"]["type"].asString() == "serial") {
    auto path = instance.PerInstanceInternalPath("mcu");
    path += "/" + instance.mcu()["uart0"]["path"].asString();
    add_hvc_serial(path);
  } else {
    add_hvc_sink();
  }

  // /dev/hvc16 = Ti50 TPM FIFO
  if (!instance.ti50_emulator().empty()) {
    // TODO
    // add_hvc_socket(PerInstanceTi50Path(instance, "direct_tpm_fifo"));
    add_hvc_sink();
  } else {
    add_hvc_sink();
  }

  if (instance.enable_jcard_simulator()) {
    // /dev/hvc17 = keymint (jcardsim implementation)
    add_hvc(instance.PerInstanceInternalPath("jcardsim_fifo_vm"));
  } else {
    add_hvc_sink();
  }

  // /dev/hvc18 = sensors control
  add_hvc(instance.PerInstanceInternalPath("sensors_control_fifo_vm"));

  // /dev/hvc19 = sensors data
  add_hvc(instance.PerInstanceInternalPath("sensors_data_fifo_vm"));

  auto disk_num = instance.virtual_disk_paths().size();
  CF_EXPECTF(VmManager::kMaxDisks >= disk_num,
             "Provided too many disks ({}), maximum {} supported", disk_num,
             VmManager::kMaxDisks);

  for (auto i = 0; i < VmManager::kMaxDisks - disk_num; i++) {
    add_hvc_sink();
  }

  CF_EXPECTF(
      hvc_num + disk_num == VmManager::kMaxDisks + VmManager::kDefaultNumHvcs,
      "HVC count ({}) + disk count ({}) is not the expected total of {} "
      "devices",
      hvc_num, disk_num, VmManager::kMaxDisks + VmManager::kDefaultNumHvcs);
  size_t i = 0;
  for (const auto& disk : instance.virtual_disk_paths()) {
    if (instance.vhost_user_block()) {
      auto block = CF_EXPECT(VhostUserBlockDevice(config, i, disk));
      commands.emplace_back(std::move(block.device_cmd));
      commands.emplace_back(std::move(block.device_logs_cmd));
      auto socket_path = std::move(block.socket_path);
      qemu_cmd.AddPrerequisite([socket_path]() -> Result<void> {
#ifdef __linux__
        return WaitForUnixSocketListeningWithoutConnect(socket_path,
                                                        /*timeoutSec=*/30);
#else
        return CF_ERR("Unhandled check if vhost user block ready.");
#endif
      });

      qemu_cmd.AddParameter("-chardev");
      qemu_cmd.AddParameter("socket,id=vhost-user-block-", i,
                            ",path=", socket_path);
      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "vhost-user-blk-pci-non-transitional,chardev=vhost-user-block-", i,
          ",id=virtio-disk", i, ",queue-size=256",
          (i == 0 ? ",bootindex=1" : ""));
    } else {
      qemu_cmd.AddParameter("-drive");
      qemu_cmd.AddParameter("file=", disk, ",if=none,id=drive-virtio-disk", i,
                            ",aio=threads");
      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "virtio-blk-pci-non-transitional,drive=drive-virtio-disk", i,
          ",id=virtio-disk", i, (i == 0 ? ",bootindex=1" : ""));
    }
    ++i;
  }

  if (is_x86 && FileExists(PstorePath(instance))) {
    // QEMU will assign the NVDIMM (ramoops pstore region) 150000000-1501fffff
    // As we will pass this to ramoops, define this region first so it is always
    // located at this address. This is currently x86 only.
    qemu_cmd.AddParameter("-object");
    qemu_cmd.AddParameter("memory-backend-file,id=objpmem0,share=on,mem-path=",
                          PstorePath(instance), ",size=", pstore_size_bytes);

    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("nvdimm,memdev=objpmem0,id=ramoops");
  }

  // QEMU does not implement virtio-pmem-pci for RISC-V yet; restore this when
  // the device has been added
  if (is_x86 || arm_pmem_supported) {
    if (access_kregistry_size_bytes > 0) {
      qemu_cmd.AddParameter("-object");
      qemu_cmd.AddParameter(
          "memory-backend-file,id=objpmem1,share=on,mem-path=",
          AccessKregistryPath(instance), ",size=", access_kregistry_size_bytes);

      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "virtio-pmem-pci,disable-legacy=on,memdev=objpmem1,id=pmem0");
    }
    if (hwcomposer_pmem_size_bytes > 0) {
      qemu_cmd.AddParameter("-object");
      qemu_cmd.AddParameter(
          "memory-backend-file,id=objpmem2,share=on,mem-path=",
          HwcomposerPmemPath(instance), ",size=", hwcomposer_pmem_size_bytes);

      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "virtio-pmem-pci,disable-legacy=on,memdev=objpmem2,id=pmem1");
    }
  }

  qemu_cmd.AddParameter("-object");
  qemu_cmd.AddParameter("rng-random,id=objrng0,filename=/dev/urandom");

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("virtio-rng-pci-non-transitional,rng=objrng0,id=rng0,",
                        "max-bytes=1024,period=2000");

  // TODO: Use the vhost-user devices instead if/when qemu is accessed via
  // webRTC instead of VNC.
  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("virtio-mouse-pci,disable-legacy=on");

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("virtio-keyboard-pci,disable-legacy=on");

#ifdef __linux__
  qemu_cmd.AddParameter("-chardev");
  qemu_cmd.AddParameter("socket,path=", SwitchesSocketPath(instance),
                        ",id=switches0");
  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter(
      "vhost-user-input-pci,chardev=switches0,indirect_desc=off,"
      "queue_reset=off");

  qemu_cmd.AddParameter("-chardev");
  qemu_cmd.AddParameter("socket,path=", RotarySocketPath(instance),
                        ",id=rotary0");
  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter(
      "vhost-user-input-pci,chardev=rotary0,indirect_desc=off,queue_reset=off");
#endif

  auto vhost_net = instance.vhost_net() ? ",vhost=on" : "";

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("virtio-balloon-pci-non-transitional,id=balloon0");

  bool has_network_devices = false;
  switch (instance.external_network_mode()) {
    case ExternalNetworkMode::kTap:
      if (instance.enable_tap_devices() && !InSandbox()) {
        has_network_devices = true;
        qemu_cmd.AddParameter("-netdev");
        qemu_cmd.AddParameter(
            "tap,id=hostnet0,ifname=", instance.mobile_tap_name(),
            ",script=no,downscript=no", vhost_net);

        qemu_cmd.AddParameter("-netdev");
        qemu_cmd.AddParameter(
            "tap,id=hostnet1,ifname=", instance.ethernet_tap_name(),
            ",script=no,downscript=no", vhost_net);

        if (!config.virtio_mac80211_hwsim()) {
          qemu_cmd.AddParameter("-netdev");
          qemu_cmd.AddParameter(
              "tap,id=hostnet2,ifname=", instance.wifi_tap_name(),
              ",script=no,downscript=no", vhost_net);
        }
      }
      break;
    case cuttlefish::ExternalNetworkMode::kSlirp: {
      has_network_devices = true;
      const std::string& host = instance.ril_gateway();
      qemu_cmd.AddParameter("-netdev");
      // TODO(schuffelen): `dns` needs to match the first `nameserver` in
      // `/etc/resolv.conf`. Implement something that generalizes beyond
      // gLinux.
      const size_t last_dot = host.rfind('.');
      if (instance.ril_prefixlen() >= 30 && last_dot != std::string::npos) {
        qemu_cmd.AddParameter("user,id=hostnet0,net=", host.substr(0, last_dot),
                              ".0/24,host=", host,
                              ",dhcpstart=", instance.ril_ipaddr(),
                              ",dns=127.0.0.1");
      } else {
        const std::string net = fmt::format("{}/{}", instance.ril_ipaddr(),
                                            instance.ril_prefixlen());
        qemu_cmd.AddParameter("user,id=hostnet0,net=", net, ",host=", host,
                              ",dns=127.0.0.1");
      }

      qemu_cmd.AddParameter("-netdev");
      qemu_cmd.AddParameter("user,id=hostnet1,net=10.0.1.1/24,dns=8.8.4.4");

      if (!config.virtio_mac80211_hwsim()) {
        qemu_cmd.AddParameter("-netdev");
        qemu_cmd.AddParameter(
            "user,id=hostnet2,net=10.0.2.1/24,dns=10.0.2.3,ipv6=off");
      }
      if (adb_over_nic) {
        qemu_cmd.AddParameter("-netdev");
        qemu_cmd.AddParameter(
            "user,id=hostnet3,net=10.0.3.1/24,dns=10.0.3.3,ipv6=off",
            ",hostfwd=tcp:127.0.0.1:", instance.adb_host_port(), "-:5555");
      }
      break;
    }
    default:
      return CF_ERRF("Unexpected net mode {}",
                     instance.external_network_mode());
  }

  if (has_network_devices) {
    // The ordering of virtio-net devices is important. Make sure any change
    // here is reflected in ethprime u-boot variable
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter(
        "virtio-net-pci-non-transitional,netdev=hostnet0,id=net0,mac=",
        instance.mobile_mac());
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter(
        "virtio-net-pci-non-transitional,netdev=hostnet1,id=net1,mac=",
        instance.ethernet_mac());
    if (!config.virtio_mac80211_hwsim()) {
      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "virtio-net-pci-non-transitional,netdev=hostnet2,id=net2,mac=",
          instance.wifi_mac());
    }
    if (adb_over_nic) {
      qemu_cmd.AddParameter("-device");
      qemu_cmd.AddParameter(
          "virtio-net-pci-non-transitional,netdev=hostnet3,id=net3,mac=",
          instance.adb_mac());
    }
  }

  if (is_x86 || is_arm) {
    qemu_cmd.AddParameter("-cpu");
    if (uses_host_cpu_flag) {
      qemu_cmd.AddParameter("host");
    } else if (arm32_on_aarch64) {
      qemu_cmd.AddParameter("cortex-a15");
    } else {
      qemu_cmd.AddParameter("max");
    }
  }

  // Explicitly enable the optional extensions of interest, in case the default
  // behavior changes upstream.
  if (is_riscv64) {
    qemu_cmd.AddParameter("-cpu");
    qemu_cmd.AddParameter("rv64", ",v=true,elen=64,vlen=128",
                          ",zba=true,zbb=true,zbs=true");
  }

  qemu_cmd.AddParameter("-msg");
  qemu_cmd.AddParameter("timestamp=on");

#ifdef __linux__
  if (instance.vhost_user_vsock()) {
    const std::string vhost_socket =
        fmt::format("{}/vsock_{}_{}/vhost.socket", TempDir(),
                    instance.vsock_guest_cid(), getuid());
    qemu_cmd.AddParameter("-chardev");
    qemu_cmd.AddParameter("socket,id=char_vsock,path=", vhost_socket);
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter(
        "vhost-user-vsock-pci-non-transitional,chardev=char_vsock");
  } else {
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("vhost-vsock-pci-non-transitional,guest-cid=",
                          instance.vsock_guest_cid());
  }
#endif

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("AC97,audiodev=audio_none");
  qemu_cmd.AddParameter("-audiodev");
  qemu_cmd.AddParameter("driver=none,id=audio_none");

  qemu_cmd.AddParameter("-device");
  qemu_cmd.AddParameter("qemu-xhci,id=xhci");

  const bool use_bt_multiport =
      instance.has_bluetooth() && !multiport_consoles.bluetooth().empty();
  const bool use_uwb_multiport =
      config.enable_host_uwb() && !multiport_consoles.uwb().empty();
  const bool use_nfc_multiport =
      config.enable_host_nfc() && !multiport_consoles.nfc().empty();
  const int multiport_count = (use_bt_multiport ? 1 : 0) +
                              (use_uwb_multiport ? 1 : 0) +
                              (use_nfc_multiport ? 1 : 0);
  if (multiport_count > 0) {
    // Dedicated controller placed after fixed PCI devices: virtio-serial.0 has
    // 31 ports sharing a 32-entry control-in virtqueue in QEMU, which overflows
    // and drops VIRTIO_CONSOLE_PORT_OPEN for virtserialport devices. Port 0 is
    // reserved by QEMU for virtconsole, so reserve 1 + multiport_count ports.
    qemu_cmd.AddParameter("-device");
    qemu_cmd.AddParameter("virtio-serial-pci-non-transitional,max_ports=",
                          1 + multiport_count, ",id=virtio-console-multiport");
    if (use_bt_multiport) {
      add_vport(instance.PerInstanceInternalPath("bt_fifo_vm"),
                multiport_consoles.bluetooth());
    }
    if (use_uwb_multiport) {
      add_vport(instance.PerInstanceInternalPath("uwb_fifo_vm"),
                multiport_consoles.uwb());
    }
    if (use_nfc_multiport) {
      add_vport(instance.PerInstanceInternalPath("nfc_fifo_vm"),
                multiport_consoles.nfc());
    }
  }

  qemu_cmd.AddParameter("-L");
  qemu_cmd.AddParameter(HostQemuBiosPath());

  if (is_riscv64) {
    qemu_cmd.AddParameter("-kernel");
    qemu_cmd.AddParameter(instance.bootloader());
  } else if (is_arm) {
    qemu_cmd.AddParameter("-bios");
    qemu_cmd.AddParameter(instance.bootloader());
  } else {
    qemu_cmd.AddParameter("-drive");
    qemu_cmd.AddParameter("if=pflash,format=raw,readonly=on,file=",
                          instance.bootloader());
    qemu_cmd.AddParameter("-drive");
    qemu_cmd.AddParameter("if=pflash,format=raw,file=", PflashPath(instance));
  }

  if (instance.gdb_port() > 0) {
    qemu_cmd.AddParameter("-S");
    qemu_cmd.AddParameter("-gdb");
    qemu_cmd.AddParameter("tcp::", instance.gdb_port());
  }

  // After all other devices are added, add some more console sinks
  // so it doesn't upset any sepolicy, but works around a QEMU warning
  // when U-Boot probes the ports between kDefaultNumHvcs and
  // kMaxSerialPorts
  while (hvc_num < kMaxSerialPorts) {
    add_hvc_sink();
  }

  commands.emplace_back(std::move(qemu_cmd), ProcessCategory::kVmm);
  return commands;
}

}  // namespace vm_manager
}  // namespace cuttlefish
