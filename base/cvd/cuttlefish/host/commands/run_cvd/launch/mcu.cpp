//
// Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/mcu.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/str_replace.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/wait_for_file.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

// timeout for the MCU channels to be created after the start command is issued
#define MCU_START_TIMEOUT 30

namespace cuttlefish {

Mcu::Mcu(const CuttlefishConfig::InstanceSpecific& instance,
         LogTeeCreator& log_tee, std::string mcu_dir)
    : mcu_dir_(std::move(mcu_dir)), instance_(instance), log_tee_(log_tee) {}

Result<std::unique_ptr<Mcu>> Mcu::Create(
    const CuttlefishConfig::InstanceSpecific& instance,
    LogTeeCreator& log_tee) {
  std::string mcu_dir;
  if (instance.mcu().type() != Json::nullValue) {
    mcu_dir = instance.PerInstanceInternalPath("/mcu/");
    CF_EXPECT(EnsureDirectoryExists(mcu_dir),
              "MCU directory cannot be created.");
  }
  return std::unique_ptr<Mcu>(new Mcu(instance, log_tee, std::move(mcu_dir)));
}

Result<std::vector<MonitorCommand>> Mcu::Commands() {
  if (!Enabled()) {
    return {};
  }

  const Json::Value start = instance_.mcu()["start-cmd"];
  CF_EXPECT(start.type() == Json::arrayValue,
            "mcu: config: start-cmd: array expected");
  CF_EXPECT(!start.empty(), "mcu: config: empty start-cmd");
  Command command(absl::StrReplaceAll(start[0].asString(),
                                      {{"${bin}", HostBinaryPath("")}}));

  for (unsigned int i = 1; i < start.size(); i++) {
    std::string param = start[i].asString();
    absl::StrReplaceAll({{"${wdir}", mcu_dir_}, {"${bin}", HostBinaryPath("")}},
                        &param);
    command.AddParameter(param);
  }

  std::vector<MonitorCommand> commands;
  commands.emplace_back(CF_EXPECT(log_tee_.CreateFullLogTee(command, "mcu")));
  commands.emplace_back(std::move(command));
  return commands;
}

std::string Mcu::Name() const { return "MCU"; }

bool Mcu::Enabled() const { return instance_.mcu().type() != Json::nullValue; }

Result<void> Mcu::WaitForAvailability() {
  if (!Enabled()) {
    return {};
  }

#ifdef __linux__
  const Json::Value control = instance_.mcu()["control"]["path"];
  if (control.type() == Json::stringValue) {
    CF_EXPECT(
        WaitForFile(mcu_dir_ + "/" + control.asString(), MCU_START_TIMEOUT));
  }
  const Json::Value uart0 = instance_.mcu()["uart0"]["path"];
  if (uart0.type() == Json::stringValue) {
    CF_EXPECT(
        WaitForFile(mcu_dir_ + "/" + uart0.asString(), MCU_START_TIMEOUT));
  }
  return {};
#else
  return CF_ERR("Cannot start the MCU emulator outside of Linux.");
#endif
}

std::unordered_set<SetupFeature*> Mcu::Dependencies() const { return {}; }

Result<void> Mcu::ResultSetup() { return {}; }

}  // namespace cuttlefish
