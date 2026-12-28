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

#pragma once

#include <string>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::vector<MonitorCommand>> BuildVhostDeviceRtcCommands(
    LogTeeCreator& log_tee, const CuttlefishConfig::InstanceSpecific& instance,
    const std::string& socket_path, const std::string& log_tee_name);

class VhostDeviceRtc : public vm_manager::VmmDependencyCommand {
 public:
  VhostDeviceRtc(LogTeeCreator& log_tee,
                 const CuttlefishConfig::InstanceSpecific& instance);

  // VmmDependencyCommand
  Result<std::vector<MonitorCommand>> Commands() override;
  bool Enabled() const override;
  Result<void> WaitForAvailability() override;

 private:
  LogTeeCreator& log_tee_;
  const CuttlefishConfig::InstanceSpecific instance_;
};

}  // namespace cuttlefish
