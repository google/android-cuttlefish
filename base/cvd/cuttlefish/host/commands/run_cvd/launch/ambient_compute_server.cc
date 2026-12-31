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

#include "cuttlefish/host/commands/run_cvd/launch/ambient_compute_server.h"

#include <signal.h>

#include <string>
#include <utility>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::vector<MonitorCommand>> AmbientComputeServer(
    const CuttlefishConfig::InstanceSpecific& instance,
    LogTeeCreator& log_tee) {
  const std::string binary = instance.ambient_compute_server_binary();
  if (binary.empty()) {
    return {};
  }

  Command command(binary);
  command.SetStopper(
      KillSubprocessFallback(SubprocessStopper([](Subprocess* proc) {
        return proc->SendSignal(SIGTERM).has_value() ? StopperResult::kSuccess
                                                     : StopperResult::kFailure;
      })));

  std::vector<MonitorCommand> commands;
  commands.emplace_back(
      CF_EXPECT(log_tee.CreateFullLogTee(command, "ambient_compute_server")),
      /*is_critical=*/false);
  commands.emplace_back(std::move(command), /*is_critical=*/false);
  return commands;
}

}  // namespace cuttlefish
