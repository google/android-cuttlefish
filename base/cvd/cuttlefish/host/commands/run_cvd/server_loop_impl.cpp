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

#include "cuttlefish/host/commands/run_cvd/server_loop_impl.h"

#include <stddef.h>
#include <unistd.h>
#include <utime.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_buf.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/fs/shared_select.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/host/commands/run_cvd/launch/snapshot_control_files.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/libs/command_util/runner/defs.h"
#include "cuttlefish/host/libs/command_util/runner/run_cvd.pb.h"
#include "cuttlefish/host/libs/command_util/util.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config_paths.h"
#include "cuttlefish/host/libs/config/data_image.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/image_aggregator/disk_image.h"
#include "cuttlefish/host/libs/image_aggregator/image_from_file.h"
#include "cuttlefish/host/libs/image_aggregator/qcow2.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/process_monitor/process_monitor.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/posix/remove.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/process/proc_file_utils.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace run_cvd_impl {

std::string_view format_as(ServerLoopImpl::DeviceStatus status) {
  switch (status) {
    case ServerLoopImpl::DeviceStatus::kUnknown:
      return "Unknown";
    case ServerLoopImpl::DeviceStatus::kActive:
      return "Active";
    case ServerLoopImpl::DeviceStatus::kSuspended:
      return "Suspended";
    case ServerLoopImpl::DeviceStatus::kGuestOff:
      return "GuestOff";
  }
}

std::ostream& operator<<(std::ostream& out,
                         ServerLoopImpl::DeviceStatus status) {
  return out << format_as(status);
}

namespace {

Result<void> CreateQcowOverlay(const std::string& crosvm_path,
                               const std::string& backing_file,
                               const std::string& output_overlay_path,
                               bool use_crosvm) {
  if (use_crosvm) {
    CF_EXPECT(Qcow2Image::CreateByCrosvm(crosvm_path, backing_file,
                                         output_overlay_path));
  } else {
    std::unique_ptr<DiskImage> backing_image =
        CF_EXPECT(ImageFromFile(backing_file));
    CF_EXPECT(Qcow2Image::CreateByQemuImg(*backing_image, backing_file,
                                          output_overlay_path));
  }
  return {};
}

}  // namespace

ServerLoopImpl::ServerLoopImpl(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const SnapshotControlFiles& snapshot_control_files,
    WebRtcController& webrtc_controller, SharedFD server)
    : config_(config),
      instance_(instance),
      snapshot_control_files_(snapshot_control_files),
      webrtc_controller_(webrtc_controller),
      server_(std::move(server)),
      vm_name_to_control_sock_{InitializeVmToControlSockPath(instance)},
      device_status_{DeviceStatus::kUnknown} {}

Result<std::unique_ptr<ServerLoopImpl>> ServerLoopImpl::Create(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const SnapshotControlFiles& snapshot_control_files,
    WebRtcController& webrtc_controller) {
  const std::string launcher_monitor_path = LauncherMonitorSocketPath(instance);
  SharedFD server = SharedFD::SocketLocalServer(launcher_monitor_path.c_str(),
                                                false, SOCK_STREAM, 0666);
  CF_EXPECTF(server->IsOpen(), "Error when opening launcher server: {}",
             server->StrError());
  return std::unique_ptr<ServerLoopImpl>(
      new ServerLoopImpl(config, instance, snapshot_control_files,
                         webrtc_controller, std::move(server)));
}

Result<void> ServerLoopImpl::Run(std::vector<MonitorCommand> commands) {
  // Monitor and restart host processes supporting the CVD
  auto process_monitor_properties = ProcessMonitor::Properties();
  process_monitor_properties.RestartSubprocesses(
      instance_.restart_subprocesses());
  process_monitor_properties.StraceLogDir(instance_.PerInstanceLogPath(""));
  process_monitor_properties.StraceCommands(config_.straced_host_executables());

  for (MonitorCommand& command : commands) {
    process_monitor_properties.AddCommand(std::move(command));
  }
  const auto& channel_to_secure_env =
      snapshot_control_files_.run_cvd_to_secure_env_fd;
  ProcessMonitor process_monitor(std::move(process_monitor_properties),
                                 channel_to_secure_env);
  {
    CF_TRACE("StartAndMonitorProcesses");
    CF_EXPECT(process_monitor.StartAndMonitorProcesses());
  }
  device_status_ = DeviceStatus::kActive;

  bool process_monitor_active = true;
  while (true) {
    // TODO: use select to handle simultaneous connections.
    SharedFDSet read_set;
    read_set.Set(server_);
    if (process_monitor_active) {
      read_set.Set(process_monitor.status());
    }

    Select(&read_set, nullptr, nullptr, nullptr);

    if (process_monitor_active && read_set.IsSet(process_monitor.status())) {
      process_monitor_active = false;
      CF_EXPECT(process_monitor.StopMonitoredProcesses());
      device_status_ = DeviceStatus::kGuestOff;
      LOG(INFO)
          << "Process monitor has exited gracefully (guest VM shut down). "
             "Server loop continuing to listen for status/restart.";
      continue;
    }

    CF_EXPECT(read_set.IsSet(server_));
    SharedFD client = Fd::Accept(*server_).value_or(Fd());
    while (client->IsOpen()) {
      auto launcher_action_with_info_result = ReadLauncherActionFromFd(client);
      if (!launcher_action_with_info_result.has_value()) {
        LOG(ERROR) << "Reading launcher command from monitor failed: "
                   << launcher_action_with_info_result.error();
        break;
      }
      auto launcher_action_opt = std::move(*launcher_action_with_info_result);
      if (!launcher_action_opt.has_value()) {
        // client disconnected
        break;
      }
      auto launcher_action = *launcher_action_opt;
      if (launcher_action.action != LauncherAction::kExtended) {
        HandleActionWithNoData(launcher_action.action, client, process_monitor);
        continue;
      }
      auto result = HandleExtended(launcher_action, process_monitor);
      auto response = LauncherResponse::kSuccess;
      if (!result.has_value()) {
        LOG(ERROR) << "Failed to handle extended action request.";
        LOG(ERROR) << result.error();
        response = LauncherResponse::kError;
      }
      const auto n_written = client->Write(&response, sizeof(response));
      if (n_written != sizeof(response)) {
        LOG(ERROR) << "Failed to write response";
      }
      // extended operations for now are 1 time request-response exchanges.
      // thus, we will close the client FD.
      client->Close();
    }
  }
}

Result<void> ServerLoopImpl::HandleExtended(
    const LauncherActionInfo& action_info, ProcessMonitor& process_monitor) {
  using ActionsCase =
      ::cuttlefish::run_cvd::ExtendedLauncherAction::ActionsCase;

  CF_EXPECT(action_info.action == LauncherAction::kExtended);
  switch (action_info.extended_action.actions_case()) {
    case ActionsCase::kSuspend: {
      VLOG(0) << "Run_cvd received suspend request.";
      CF_EXPECT_NE(device_status_.load(), DeviceStatus::kGuestOff,
                   "Device is powered off, cannot suspend");
      if (device_status_.load() == DeviceStatus::kActive) {
        CF_EXPECT(HandleSuspend(process_monitor));
      }
      device_status_ = DeviceStatus::kSuspended;
      return {};
    }
    case ActionsCase::kResume: {
      VLOG(0) << "Run_cvd received resume request.";
      CF_EXPECT_NE(device_status_.load(), DeviceStatus::kGuestOff,
                   "Device is powered off, cannot resume");
      if (device_status_.load() == DeviceStatus::kSuspended) {
        CF_EXPECT(HandleResume(process_monitor));
      }
      device_status_ = DeviceStatus::kActive;
      return {};
    }
    case ActionsCase::kSnapshotTake: {
      VLOG(0) << "Run_cvd received snapshot request.";
      CF_EXPECT_EQ(device_status_.load(), DeviceStatus::kSuspended,
                   "The device is not suspended, and snapshot cannot be taken");
      CF_EXPECT(
          HandleSnapshotTake(action_info.extended_action.snapshot_take()));
      return {};
    }
    case ActionsCase::kStartScreenRecording: {
      VLOG(0) << "Run_cvd received start screen recording request.";
      CF_EXPECT_EQ(device_status_.load(), DeviceStatus::kActive,
                   "Device is not active, cannot start screen recording");
      CF_EXPECT(HandleStartScreenRecording());
      return {};
    }
    case ActionsCase::kStopScreenRecording: {
      VLOG(0) << "Run_cvd received stop screen recording request.";
      CF_EXPECT_EQ(device_status_.load(), DeviceStatus::kActive,
                   "Device is not active, cannot stop screen recording");
      CF_EXPECT(HandleStopScreenRecording());
      return {};
    }
    case ActionsCase::kScreenshotDisplay: {
      VLOG(0) << "Run_cvd received screenshot display request.";
      CF_EXPECT_EQ(device_status_.load(), DeviceStatus::kActive,
                   "Device is not active, cannot take screenshot");
      const auto& request = action_info.extended_action.screenshot_display();
      CF_EXPECT(HandleScreenshotDisplay(request));
      return {};
    }
    default:
      return CF_ERR("Unsupported ExtendedLauncherAction");
  }
}

void ServerLoopImpl::HandleActionWithNoData(const LauncherAction action,
                                            const SharedFD& client,
                                            ProcessMonitor& process_monitor) {
  switch (action) {
    case LauncherAction::kStop: {
      auto stop = process_monitor.StopMonitoredProcesses();
      if (stop.has_value()) {
        auto response = LauncherResponse::kSuccess;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        std::exit(0);
      } else {
        LOG(ERROR) << "Failed to stop subprocesses:\n" << stop.error();
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
      }
      break;
    }
    case LauncherAction::kFail: {
      auto stop = process_monitor.StopMonitoredProcesses();
      if (stop.has_value()) {
        auto response = LauncherResponse::kSuccess;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        std::exit(RunnerExitCodes::kVirtualDeviceBootFailed);
      } else {
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        LOG(ERROR) << "Failed to stop subprocesses:\n" << stop.error();
      }
      break;
    }
    case LauncherAction::kStatus: {
      // TODO(schuffelen): Return more information on a side channel.
      // Note: When device_status_ == DeviceStatus::kGuestOff, returning
      // kSuccess keeps the socket responsive so that `cvd restart` can power
      // the VM back on. Because `cvd status` hardcodes "Running" upon
      // receiving LauncherResponse::kSuccess, reporting a distinct
      // "Powered Off" status requires extending the
      // LauncherAction/LauncherResponse protocol.
      auto response = LauncherResponse::kSuccess;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));
      break;
    }
    case LauncherAction::kPowerwash: {
      LOG(INFO) << "Received a Powerwash request from the monitor socket";
      const auto& disks = instance_.virtual_disk_paths();
      auto overlay = instance_.PerInstancePath("overlay.img");
      if (std::find(disks.begin(), disks.end(), overlay) == disks.end()) {
        LOG(ERROR) << "Powerwash unsupported with --use_overlay=false";
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        break;
      }

      auto stop = process_monitor.StopMonitoredProcesses();
      if (!stop.has_value()) {
        LOG(ERROR) << "Stopping processes failed:\n" << stop.error();
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        break;
      }
      if (!PowerwashFiles()) {
        LOG(ERROR) << "Powerwashing files failed.";
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        break;
      }
      auto response = LauncherResponse::kSuccess;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));

      RestartRunCvd(client->UNMANAGED_Dup());
      // RestartRunCvd should not return, so something went wrong.
      response = LauncherResponse::kError;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));
      LOG(FATAL) << "run_cvd in a bad state";
      break;
    }
    case LauncherAction::kRestart: {
      auto stop = process_monitor.StopMonitoredProcesses();
      if (!stop.has_value()) {
        LOG(ERROR) << "Stopping processes failed:\n" << stop.error();
        auto response = LauncherResponse::kError;
        // TODO(schuffelen): Handle unused result
        (void)client->Write(&response, sizeof(response));
        break;
      }
      DeleteFifos();

      auto response = LauncherResponse::kSuccess;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));
      RestartRunCvd(client->UNMANAGED_Dup());
      // RestartRunCvd should not return, so something went wrong.
      response = LauncherResponse::kError;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));
      LOG(FATAL) << "run_cvd in a bad state";
      break;
    }
    default:
      LOG(ERROR) << "Unrecognized launcher action: "
                 << static_cast<char>(action);
      auto response = LauncherResponse::kError;
      // TODO(schuffelen): Handle unused result
      (void)client->Write(&response, sizeof(response));
      break;
  }
}

void ServerLoopImpl::DeleteFifos() {
  CF_TRACE("DeleteFifos");

  // TODO(schuffelen): Create these FIFOs in assemble_cvd instead of run_cvd.
  std::vector<std::string> pipes = {
      KernelLogPipeName(instance_),
      ConsoleInPipeName(instance_),
      ConsoleOutPipeName(instance_),
      LogcatPipeName(instance_),
      instance_.PerInstanceInternalPath("keymaster_fifo_vm.in"),
      instance_.PerInstanceInternalPath("keymaster_fifo_vm.out"),
      instance_.PerInstanceInternalPath("keymint_fifo_vm.in"),
      instance_.PerInstanceInternalPath("keymint_fifo_vm.out"),
      instance_.PerInstanceInternalPath("gatekeeper_fifo_vm.in"),
      instance_.PerInstanceInternalPath("gatekeeper_fifo_vm.out"),
      instance_.PerInstanceInternalPath("oemlock_fifo_vm.in"),
      instance_.PerInstanceInternalPath("oemlock_fifo_vm.out"),
      instance_.PerInstanceInternalPath("gnsshvc_fifo_vm.in"),
      instance_.PerInstanceInternalPath("gnsshvc_fifo_vm.out"),
      instance_.PerInstanceInternalPath("locationhvc_fifo_vm.in"),
      instance_.PerInstanceInternalPath("locationhvc_fifo_vm.out"),
      instance_.PerInstanceInternalPath("sensors_control_fifo_vm.in"),
      instance_.PerInstanceInternalPath("sensors_control_fifo_vm.out"),
      instance_.PerInstanceInternalPath("sensors_data_fifo_vm.in"),
      instance_.PerInstanceInternalPath("sensors_data_fifo_vm.out"),
  };
  for (const auto& pipe : pipes) {
    unlink(pipe.c_str());
  }
}

bool ServerLoopImpl::PowerwashFiles() {
  CF_TRACE("PowerwashFiles");

  DeleteFifos();

  // TODO(b/269669405): Figure out why this file is not being deleted
  unlink(instance_.CrosvmSocketPath().c_str());
  unlink(instance_.OpenwrtCrosvmSocketPath().c_str());

  // TODO(schuffelen): Clean up duplication with assemble_cvd
  unlink(instance_.PerInstancePath("NVChip").c_str());
  const std::string ti50_dir = PerInstanceTi50Path(instance_);
  if (DirectoryExists(ti50_dir, /* follow_symlinks */ false)) {
    const Result<void> rm_res = RecursivelyRemoveDirectory(ti50_dir);
    if (!rm_res.has_value()) {
      LOG(ERROR) << "Failed to remove ti50 directory: " << rm_res.error();
    }
  }
  const Result<void> mkdir_res = EnsureDirectoryExists(ti50_dir);
  if (!mkdir_res.has_value()) {
    LOG(ERROR) << "Failed to recreate ti50 directory: " << mkdir_res.error();
  }
  const std::string jcardsim_state_dir =
      instance_.PerInstanceInternalPath("jcardsim_state");
  if (DirectoryExists(jcardsim_state_dir, /* follow_symlinks */ false)) {
    const Result<void> rm_res = RecursivelyRemoveDirectory(jcardsim_state_dir);
    if (!rm_res.has_value()) {
      LOG(ERROR) << "Failed to remove jcardsim_state directory: "
                 << rm_res.error();
    }
  }

  const std::string kregistry_path = AccessKregistryPath(instance_);
  unlink(kregistry_path.c_str());
  // TODO: b/471069557 - diagnose unused
  (void)CreateBlankEmptyImage(kregistry_path, 2 /* mb */);

  const std::string hwcomposer_pmem_path = HwcomposerPmemPath(instance_);
  unlink(hwcomposer_pmem_path.c_str());
  // TODO: b/471069557 - diagnose unused
  (void)CreateBlankEmptyImage(hwcomposer_pmem_path, 2 /* mb */);

  auto pstore_path = PstorePath(instance_);
  unlink(pstore_path.c_str());
  // TODO: b/471069557 - diagnose unused
  (void)CreateBlankEmptyImage(pstore_path, 2 /* mb */);

  auto sdcard_path = instance_.sdcard_path();
  auto sdcard_size = FileSize(sdcard_path);
  unlink(sdcard_path.c_str());
  // round up
  auto sdcard_mb_size = (sdcard_size + (1 << 20) - 1) / (1 << 20);
  VLOG(0) << "Size in mb is " << sdcard_mb_size;
  // TODO: b/471069557 - diagnose unused
  (void)CreateBlankSdcardImage(sdcard_path, sdcard_mb_size);

  struct OverlayFile {
    std::string name;
    std::string composite_disk_path;
    bool use_crosvm;

    OverlayFile(std::string name, std::string composite_disk_path,
                bool use_crosvm)
        : name(std::move(name)),
          composite_disk_path(std::move(composite_disk_path)),
          use_crosvm(use_crosvm) {}
  };
  std::vector<OverlayFile> overlay_files{OverlayFile(
      "overlay.img", instance_.os_composite_disk_path(),
      VmManagerIsCrosvm(config_) ||
          (VmManagerIsQemu(config_) && instance_.vhost_user_block()))};
  if (instance_.ap_boot_flow() != APBootFlow::None) {
    overlay_files.emplace_back(OverlayFile("ap_overlay.img",
                                           instance_.ap_composite_disk_path(),
                                           VmManagerIsCrosvm(config_)));
  }
  for (const auto& overlay_file : overlay_files) {
    std::string overlay_path = instance_.PerInstancePath(overlay_file.name);
    const std::string& composite_disk_path = overlay_file.composite_disk_path;

    unlink(overlay_path.c_str());
    Result<void> overlay_res =
        CreateQcowOverlay(instance_.crosvm_binary(), composite_disk_path,
                          overlay_path, overlay_file.use_crosvm);
    if (!overlay_res.has_value()) {
      LOG(ERROR) << "CreateQcowOverlay failed: "
                 << overlay_res.error().FormatForEnv();
      return false;
    }

    // Fixes an error in the snapshot-restore-powerwash-snapshot-restore flow,
    // where otherwise the composite disk looks older than the member partitions
    // which were regenerated above.
    if (utime(composite_disk_path.c_str(), nullptr) < 0) {
      LOG(ERROR) << "Failed to update composite disk time" << StrError();
    }
  }

  return true;
}

void ServerLoopImpl::RestartRunCvd(int notification_fd) {
  // On device creation, if the file "restore" exists, a restore of the device
  // occurs. This means a restart will instead perform a restore, which is
  // undesired behavior. Always try to delete the file "restore" if a restart is
  // requested.
  if (IsRestoring(config_)) {
    CHECK(RemoveFile(config_.AssemblyPath("restore")).has_value());
  }
  auto config_path = config_.AssemblyPath("cuttlefish_config.json");
  SharedFD followup_stdin = Fd::MemfdCreate("pseudo_stdin").value_or(Fd());
  WriteAll(followup_stdin, config_path + "\n");
  // NOLINTNEXTLINE(misc-include-cleaner): unistd.h provides SEEK_SET
  followup_stdin->LSeek(0, SEEK_SET);
  followup_stdin->UNMANAGED_Dup2(0);

  auto argv_vec = gflags::GetArgvs();
  std::unique_ptr<char*[]> argv(new char*[argv_vec.size() + 2]);
  for (size_t i = 0; i < argv_vec.size(); i++) {
    argv[i] = argv_vec[i].data();
  }
  // Will take precedence over any earlier arguments.
  std::string reboot_notification =
      "-reboot_notification_fd=" + std::to_string(notification_fd);
  argv[argv_vec.size()] = reboot_notification.data();
  argv[argv_vec.size() + 1] = nullptr;

  Result<std::string> exe = GetExecutablePath(getpid());
  if (!exe.has_value()) {
    LOG(ERROR) << "Cannot find own executable: " << exe.error().FormatForEnv();
    return;
  }
  execv(exe->c_str(), argv.get());
  // execve should not return, so something went wrong.
  PLOG(ERROR) << "execv returned: ";
}

Result<std::string> ServerLoopImpl::VmControlSocket() const {
  CF_EXPECT_EQ(config_.vm_manager(), VmmMode::kCrosvm,
               "Other VMs but crosvm is not yet supported.");
  return instance_.CrosvmSocketPath();
}

}  // namespace run_cvd_impl
}  // namespace cuttlefish
