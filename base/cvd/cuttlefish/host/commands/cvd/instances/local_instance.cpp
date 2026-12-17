/*
 * Copyright (C) 2024 The Android Open Source Project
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

#include "cuttlefish/host/commands/cvd/instances/local_instance.h"

#include <fmt/format.h>
#include <signal.h>  // IWYU pragma: keep: siginfo_t
#include <sys/un.h>
#include <sys/wait.h>  // IWYU pragma: keep: WEXITED

#include <chrono>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "json/reader.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/cvd/cli/commands/host_tool_target.h"
#include "cuttlefish/host/commands/cvd/cli/utils.h"
#include "cuttlefish/host/commands/cvd/instances/cvd_persistent_data.pb.h"
#include "cuttlefish/host/commands/cvd/instances/status_fetcher.h"
#include "cuttlefish/host/commands/cvd/utils/common.h"
#include "cuttlefish/host/libs/command_util/runner/defs.h"
#include "cuttlefish/host/libs/command_util/util.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/screen_recording_controls/screen_recording_controls.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

namespace {
constexpr int BASE_ADB_PORT = 6520;
constexpr int BASE_INSTANCE_ID = 1;

void AddEnvironmentForInstance(Command& cmd, const LocalInstance& instance) {
  cmd.AddEnvironmentVariable("HOME", instance.HomeDirectory());
  cmd.AddEnvironmentVariable(kAndroidHostOut, instance.HostArtifactsPath());
  cmd.AddEnvironmentVariable(kAndroidSoongHostOut,
                             instance.HostArtifactsPath());
}

}  // namespace

LocalInstance::LocalInstance(std::shared_ptr<cvd::InstanceGroup> group_proto,
                             cvd::Instance* instance_proto)
    : group_proto_(group_proto), instance_proto_(instance_proto) {}

void LocalInstance::SetState(cvd::InstanceState state) {
  instance_proto_->set_state(state);
}

std::string LocalInstance::InstanceDirectory() const {
  std::string to_ret = fmt::format("{}/cuttlefish/instances/cvd-{}",
                                   group_proto_->home_directory(), Id());
  if (!FileExists(to_ret)) {
    // Legacy launchers create cuttlefish_runtime.{$ID}
    to_ret = fmt::format("{}/cuttlefish_runtime.{}",
                         group_proto_->home_directory(), Id());
  }
  return to_ret;
}

int LocalInstance::AdbPort() const {
  // The instance id is zero for a very short time between the load and create
  // commands. The adb_port property should not be accessed during that time,
  // but return an invalid port number just in case.
  if (Id() == 0) {
    return 0;
  }
  // run_cvd picks this port from the instance id and doesn't provide a flag
  // to change in cvd_internal_flag
  return BASE_ADB_PORT + Id() - BASE_INSTANCE_ID;
}

std::string LocalInstance::AssemblyDirectory() const {
  return AssemblyDirFromHome(HomeDirectory());
}

bool LocalInstance::IsActive() const {
  switch (State()) {
    case cvd::INSTANCE_STATE_RUNNING:
    case cvd::INSTANCE_STATE_STARTING:
    case cvd::INSTANCE_STATE_STOPPING:
    case cvd::INSTANCE_STATE_PREPARING:
    case cvd::INSTANCE_STATE_UNREACHABLE:
      return true;
    case cvd::INSTANCE_STATE_UNSPECIFIED:
    case cvd::INSTANCE_STATE_STOPPED:
    case cvd::INSTANCE_STATE_PREPARE_FAILED:
    case cvd::INSTANCE_STATE_BOOT_FAILED:
    case cvd::INSTANCE_STATE_CANCELLED:
      return false;
    // Include these just to avoid the warning
    default:
      LOG(FATAL) << "Invalid instance state: " << State();
  }
  return false;
}

bool LocalInstance::CanConnectToLauncherMonitor(
    std::chrono::seconds timeout) const {
  return GetLauncherMonitor(timeout).has_value();
}

Result<Json::Value> LocalInstance::FetchStatus(std::chrono::seconds timeout) {
  return CF_EXPECT(FetchInstanceStatus(*this, timeout));
}

Result<void> LocalInstance::PressPowerBtn() {
  auto bin_check = HostToolTarget(HostArtifactsPath()).GetPowerBtnBinPath();
  if (bin_check.has_value()) {
    return PressPowerBtnLegacy();
  }

  std::unique_ptr<const CuttlefishConfig> config =
      CuttlefishConfig::GetFromFile(InstanceDirectory() +
                                    "/cuttlefish_config.json");
  CF_EXPECT_EQ(config->vm_manager(), VmmMode::kCrosvm,
               "powerbtn not supported in vm manager " << config->vm_manager());
  auto instance = config->ForInstance(Id());

  Command command = Command(instance.crosvm_binary())
                        .AddParameter("powerbtn")
                        .AddParameter(instance.CrosvmSocketPath());

  LOG(INFO) << "Pressing power button";
  CF_EXPECT(RunAndCaptureStdout(std::move(command)));
  return {};
}

Result<void> LocalInstance::PressPowerBtnLegacy() {
  Command cmd(
      CF_EXPECT(HostToolTarget(HostArtifactsPath()).GetPowerBtnBinPath()));

  cmd.AddParameter("--instance_num=", Id());
  cmd.SetEnvironment({});
  AddEnvironmentForInstance(cmd, *this);

  VLOG(0) << "Executing: " << cmd.ToString();

  // NOLINTNEXTLINE(misc-include-cleaner): <signal.h>, <sys/wait.h>
  siginfo_t infop = CF_EXPECT(cmd.Start().Wait(WEXITED));
  CF_EXPECT(CheckProcessExitedNormally(infop));

  return {};
}

Result<void> LocalInstance::Restart(std::chrono::seconds launcher_timeout,
                                    std::chrono::seconds boot_timeout) {
  SharedFD monitor_socket = CF_EXPECT(GetLauncherMonitor(launcher_timeout));

  LOG(INFO) << "Requesting restart";
  CF_EXPECT(RunLauncherAction(monitor_socket, LauncherAction::kRestart,
                              launcher_timeout.count()));

  LOG(INFO) << "Waiting for device to boot up again";
  CF_EXPECT(WaitForRead(monitor_socket, boot_timeout.count()));
  RunnerExitCodes boot_exit_code = CF_EXPECT(ReadExitCode(monitor_socket));
  CF_EXPECT(boot_exit_code != RunnerExitCodes::kVirtualDeviceBootFailed,
            "Boot failed");
  CF_EXPECTF(boot_exit_code == RunnerExitCodes::kSuccess, "Unknown response {}",
             static_cast<int>(boot_exit_code));

  LOG(INFO) << "Restart successful";
  return {};
}

Result<void> LocalInstance::PowerWash(std::chrono::seconds launcher_timeout,
                                      std::chrono::seconds boot_timeout) {
  SharedFD monitor_socket = CF_EXPECT(GetLauncherMonitor(launcher_timeout));

  LOG(INFO) << "Requesting powerwash";
  CF_EXPECT(RunLauncherAction(monitor_socket, LauncherAction::kPowerwash,
                              launcher_timeout.count()));

  LOG(INFO) << "Waiting for device to boot up again";
  CF_EXPECT(WaitForRead(monitor_socket, boot_timeout.count()));
  RunnerExitCodes boot_exit_code = CF_EXPECT(ReadExitCode(monitor_socket));
  CF_EXPECT(boot_exit_code != RunnerExitCodes::kVirtualDeviceBootFailed,
            "Boot failed");
  CF_EXPECTF(boot_exit_code == RunnerExitCodes::kSuccess, "Unknown response {}",
             static_cast<int>(boot_exit_code));

  LOG(INFO) << "Powerwash successful";

  return {};
}

Result<std::vector<std::string>> LocalInstance::ListRecordings() {
  std::string recordings_dir = fmt::format("{}/recording", InstanceDirectory());
  std::vector<std::string> files = CF_EXPECT(DirectoryContents(recordings_dir));
  for (std::string& file : files) {
    file = fmt::format("{}/{}", recordings_dir, file);
  }
  return files;
}

Result<void> LocalInstance::StartRecording(
    std::chrono::seconds launcher_timeout) {
  CF_EXPECT(State() == cvd::INSTANCE_STATE_STARTING ||
                State() == cvd::INSTANCE_STATE_RUNNING,
            "Instance must be running to be recorded");
  CuttlefishConfig::InstanceSpecific instance_config =
      CF_EXPECT(GetInstanceConfig(), "Failed to load instance config");
  CF_EXPECT(StartScreenRecording(instance_config, launcher_timeout));
  return {};
}

Result<void> LocalInstance::StopRecording(
    std::chrono::seconds launcher_timeout) {
  CF_EXPECT(State() == cvd::INSTANCE_STATE_STARTING ||
                State() == cvd::INSTANCE_STATE_RUNNING,
            "Instance must be running to be recorded");
  CuttlefishConfig::InstanceSpecific instance_config =
      CF_EXPECT(GetInstanceConfig(), "Failed to load instance config");
  CF_EXPECT(StopScreenRecording(instance_config, launcher_timeout));
  return {};
}

std::string LocalInstance::config_file_path() const {
  return HomeDirectory() + "/.cuttlefish_config.json";
}

Result<Json::Value> LocalInstance::ReadJsonConfig() const {
  Json::CharReaderBuilder builder;
  std::string config_file = config_file_path();
  std::ifstream ifs(config_file);
  std::string errorMessage;
  Json::Value config;
  bool parsed = Json::parseFromStream(builder, ifs, &config, &errorMessage);
  CF_EXPECTF(std::move(parsed), "Could not read config file {}: {}",
             config_file, errorMessage);
  return config;
}

Result<const CuttlefishConfig*> LocalInstance::LoadConfig() {
  if (!UNSAFE_config_) {
    UNSAFE_config_ = CuttlefishConfig::GetFromFile(config_file_path());
    CF_EXPECT(UNSAFE_config_ != nullptr, "Failed to load config from file");
  }
  return UNSAFE_config_.get();
}

Result<const CuttlefishConfig::InstanceSpecific>
LocalInstance::GetInstanceConfig() {
  const CuttlefishConfig* config = CF_EXPECT(LoadConfig());
  return config->ForInstance(Id());
}

Result<std::string> LocalInstance::UDSDirectory() const {
  // Newer cuttlefish instances put launcher monitor socket in a directory
  // under /tmp, and store this path in the config. Older instances just put
  // them in the instance directory.
  Json::Value config = CF_EXPECT(ReadJsonConfig());
  if (config.isMember("instances_uds_dir") &&
      config["instances_uds_dir"].isString()) {
    return fmt::format("{}/cvd-{}", config["instances_uds_dir"].asString(),
                       Id());
  }
  return InstanceDirectory();
}

Result<SharedFD> LocalInstance::GetLauncherMonitor(
    std::chrono::seconds timeout) const {
  // Newer cuttlefish instances put launcher monitor socket in a directory
  // under /tmp, and store this path in the config. Older instances just put
  // them in the instance directory.
  std::string uds_dir = InstanceDirectory();
  if (Result<Json::Value> config = ReadJsonConfig();
      config.has_value() && config->isMember("instances_uds_dir") &&
      (*config)["instances_uds_dir"].isString()) {
    uds_dir = fmt::format("{}/cvd-{}",
                          (*config)["instances_uds_dir"].asString(), Id());
  }
  std::string monitor_path = uds_dir + "/launcher_monitor.sock";
  CF_EXPECTF(FileExists(monitor_path),
             "Launcher monitor socket ({}) does not exist", monitor_path);
  CF_EXPECTF(monitor_path.size() < sizeof(sockaddr_un::sun_path),
             "Launcher monitor socket path ({}) exceeds AF_UNIX limit",
             monitor_path);
  return CF_EXPECTF(
      Fd::SocketLocalClient(monitor_path, false, SOCK_STREAM, timeout.count()),
      "Failed to connect to instance monitor socket ({})", monitor_path);
}

Result<std::vector<std::string>> LocalInstance::LogsFilenames() const {
  if (!FileExists(InstanceDirectory())) {
    VLOG(0) << "Instance directory \"" << InstanceDirectory()
            << "\" does not exist";
    return {};
  }
  std::string logs_dir = InstanceDirectory() + "/logs";
  if (!FileExists(logs_dir)) {
    VLOG(0) << "Instance logs directory \"" << logs_dir << "\" does not exist";
    return {};
  }
  std::vector<std::string> result = {};
  auto callback = [&result](const std::string& filename) -> Result<void> {
    result.push_back(filename);
    return {};
  };
  CF_EXPECT(WalkDirectory(logs_dir, callback));
  return result;
}

Result<std::set<std::string>> LocalInstance::InputDevices() const {
  std::string uds_dir =
      CF_EXPECT(UDSDirectory(), "Unable to get instance's UDS directory") +
      "/internal";
  std::vector<std::string> files = CF_EXPECT(DirectoryContents(uds_dir));
  std::set<std::string> event_devices;
  for (absl::string_view file : files) {
    if (absl::ConsumeSuffix(&file, ".events.in") ||
        absl::ConsumeSuffix(&file, ".events.out")) {
      event_devices.emplace(file);
    }
  }
  return event_devices;
}

Result<Fd> LocalInstance::NewCaptureInputDeviceEventsConn(
    const std::string& device_name) const {
  std::set<std::string> devices = CF_EXPECT(InputDevices());
  CF_EXPECTF(devices.find(device_name) != devices.end(),
             "'{}' not found among existing input devices ({})", device_name,
             absl::StrJoin(devices, ", "));
  std::string uds_dir =
      CF_EXPECT(UDSDirectory(), "Unable to get instance's UDS directory");
  std::string socket =
      fmt::format("{}/internal/{}.events.out", uds_dir, device_name);
  return CF_EXPECTF(Fd::SocketLocalClient(socket, false, SOCK_STREAM),
                    "Unable to connect to {}'s capture socket", device_name);
}

Result<Fd> LocalInstance::NewInjectInputDeviceEventsConn(
    const std::string& device_name) const {
  std::set<std::string> devices = CF_EXPECT(InputDevices());
  CF_EXPECTF(devices.find(device_name) != devices.end(),
             "'{}' not found among existing input devices ({})", device_name,
             absl::StrJoin(devices, ", "));
  std::string uds_dir =
      CF_EXPECT(UDSDirectory(), "Unable to get instance's UDS directory");
  std::string socket =
      fmt::format("{}/internal/{}.events.in", uds_dir, device_name);
  return CF_EXPECTF(Fd::SocketLocalClient(socket, false, SOCK_STREAM),
                    "Unable to connect to {}'s inject socket", device_name);
}

}  // namespace cuttlefish
