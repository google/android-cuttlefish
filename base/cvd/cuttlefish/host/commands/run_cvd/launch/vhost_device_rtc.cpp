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

#include "cuttlefish/host/commands/run_cvd/launch/vhost_device_rtc.h"

#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "fruit/macro.h"

#include "cuttlefish/common/libs/utils/wait_for_unix_socket.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/config_instance_derived.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/posix/remove_file_if_exists.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class VhostDeviceRtc : public vm_manager::VmmDependencyCommand {
 public:
  INJECT(VhostDeviceRtc(LogTeeCreator& log_tee,
                        const CuttlefishConfig::InstanceSpecific& instance));

  // CommandSource
  Result<std::vector<MonitorCommand>> Commands() override;

  // SetupFeature
  std::string Name() const override;
  bool Enabled() const override;

  Result<void> WaitForAvailability() override;

 private:
  std::unordered_set<SetupFeature*> Dependencies() const override { return {}; }
  Result<void> ResultSetup() override { return {}; }

  LogTeeCreator& log_tee_;
  const CuttlefishConfig::InstanceSpecific instance_;
};

VhostDeviceRtc::VhostDeviceRtc(
    LogTeeCreator& log_tee, const CuttlefishConfig::InstanceSpecific& instance)
    : log_tee_(log_tee), instance_(instance) {}

Result<std::vector<MonitorCommand>> VhostDeviceRtc::Commands() {
  const std::string socket_path = VhostUserRtcSocketPath(instance_);
  CF_EXPECT(RemoveFileIfExists(socket_path));

  Command command(ProcessRestarterBinary());
  command.AddParameter("-when_killed");
  command.AddParameter("-when_dumped");
  command.AddParameter("-when_exited_with_failure");
  command.AddParameter("--");
  command.AddParameter(HostBinaryPath("vhost_device_rtc"));
  const std::set<VhostUserRtcClock> clocks =
      CF_EXPECT(instance_.vhost_user_rtc_available_clocks());

  command.AddParameter("--socket-path");
  command.AddParameter(socket_path);
  if (!clocks.contains(VhostUserRtcClock::kHostUtc)) {
    command.AddParameter("--no-utc");
  }
  if (!clocks.contains(VhostUserRtcClock::kHostTai)) {
    command.AddParameter("--no-tai");
  }
  if (!clocks.contains(VhostUserRtcClock::kHostMonotonic)) {
    command.AddParameter("--no-monotonic");
  }
  if (!instance_.vhost_user_rtc_alarm()) {
    command.AddParameter("--no-offer-alarm");
  }
  command.AddEnvironmentVariable("RUST_BACKTRACE", "1");
  command.AddEnvironmentVariable("RUST_LOG", "debug");

  LOG(INFO) << "VhostDeviceRtc socket path is: " << socket_path;

  std::vector<MonitorCommand> commands;
  commands.emplace_back(
      CF_EXPECT(log_tee_.CreateFullLogTee(command, "vhost_device_rtc")));
  commands.emplace_back(std::move(command));
  return commands;
}

std::string VhostDeviceRtc::Name() const { return "VhostDeviceRtc"; }

bool VhostDeviceRtc::Enabled() const {
#ifdef __linux__
  return instance_.vhost_user_rtc();
#else
  return false;
#endif
}

Result<void> VhostDeviceRtc::WaitForAvailability() {
#ifdef __linux__
  if (Enabled()) {
    CF_EXPECT(WaitForUnixSocketListeningWithoutConnect(
        VhostUserRtcSocketPath(instance_), 30));
  }
#endif
  return {};
}

}  // namespace

fruit::Component<
    fruit::Required<LogTeeCreator, const CuttlefishConfig::InstanceSpecific>>
VhostDeviceRtcComponent() {
  return fruit::createComponent()
      .addMultibinding<vm_manager::VmmDependencyCommand, VhostDeviceRtc>()
      .addMultibinding<CommandSource, VhostDeviceRtc>()
      .addMultibinding<SetupFeature, VhostDeviceRtc>();
}

}  // namespace cuttlefish
