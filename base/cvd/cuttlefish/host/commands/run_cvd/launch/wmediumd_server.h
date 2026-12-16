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

#pragma once

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Waits for an externally-started wmediumd server to be ready when this
// instance does not start wmediumd itself.
Result<void> ValidateWmediumdService(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance);

class WmediumdServer : public vm_manager::VmmDependencyCommand {
 public:
  static Result<std::unique_ptr<WmediumdServer>> Create(
      const CuttlefishConfig::EnvironmentSpecific& environment,
      const CuttlefishConfig::InstanceSpecific& instance,
      LogTeeCreator& log_tee, GrpcSocketCreator& grpc_socket);

  // CommandSource
  Result<std::vector<MonitorCommand>> Commands() override;

  // SetupFeature
  std::string Name() const override;
  bool Enabled() const override;

  Result<void> WaitForAvailability() override;

 private:
  WmediumdServer(const CuttlefishConfig::EnvironmentSpecific& environment,
                 const CuttlefishConfig::InstanceSpecific& instance,
                 LogTeeCreator& log_tee, GrpcSocketCreator& grpc_socket,
                 std::string config_path);

  std::unordered_set<SetupFeature*> Dependencies() const override;
  Result<void> ResultSetup() override;

  const CuttlefishConfig::EnvironmentSpecific& environment_;
  const CuttlefishConfig::InstanceSpecific instance_;
  LogTeeCreator& log_tee_;
  GrpcSocketCreator& grpc_socket_;
  std::string config_path_;
};

}  // namespace cuttlefish
