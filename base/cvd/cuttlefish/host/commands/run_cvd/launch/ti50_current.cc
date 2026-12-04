//
// Copyright (C) 2024 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/ti50_current.h"

#include <signal.h>

#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Ti50Emulator::Ti50Emulator(const CuttlefishConfig::InstanceSpecific& instance,
                           LogTeeCreator& log_tee)
    : instance_(instance), log_tee_(log_tee) {}

Result<std::vector<MonitorCommand>> Ti50Emulator::Commands() {
  if (!Enabled()) {
    LOG(ERROR) << "ti50 emulator is not enabled";
    return {};
  }

#ifndef __linux__
  return CF_ERR("Cannot start the ti50 emulator outside of Linux.");
#endif

  Command command(instance_.ti50_emulator());
  command.AddParameter("-s");
  command.AddParameter("--autonomous_ap_reset");
  command.AddParameter("-p=", PerInstanceTi50Path(instance_));
  command.SetStopper(
      KillSubprocessFallback(SubprocessStopper([](Subprocess* proc) {
        return proc->SendSignal(SIGTERM).has_value() ? StopperResult::kSuccess
                                                     : StopperResult::kFailure;
      })));

  std::vector<MonitorCommand> commands;
  commands.emplace_back(CF_EXPECT(log_tee_.CreateFullLogTee(command, "ti50")));
  commands.emplace_back(std::move(command));
  return commands;
}

std::string Ti50Emulator::Name() const { return "Ti50Emulator"; }

bool Ti50Emulator::Enabled() const {
  return !instance_.ti50_emulator().empty();
}

Result<void> Ti50Emulator::WaitForAvailability() {
  if (!Enabled()) {
    return {};
  }

  Command status_cmd(instance_.ti50_emulator());
  status_cmd.AddParameter("-p=", PerInstanceTi50Path(instance_));
  status_cmd.AddParameter("status");
  status_cmd.AddParameter("--timeout=5s");

  std::string stdout_str;
  std::string stderr_str;
  const int ret = RunWithManagedStdio(std::move(status_cmd), nullptr,
                                      &stdout_str, &stderr_str);
  CF_EXPECTF(ret == 0, "ti50 emulator status command failed (exit {}): {}", ret,
             stderr_str);
  const Json::Value status_json = CF_EXPECT(ParseJson(stdout_str));
  CF_EXPECT(status_json.isObject() && status_json["status"] == "ok",
            "ti50 emulator status not ok: " << stdout_str);
  LOG(INFO) << "ti50 emulator is ready: " << stdout_str;
  return {};
}

std::unordered_set<SetupFeature*> Ti50Emulator::Dependencies() const {
  return {};
}

Result<void> Ti50Emulator::ResultSetup() { return {}; }

}  // namespace cuttlefish
