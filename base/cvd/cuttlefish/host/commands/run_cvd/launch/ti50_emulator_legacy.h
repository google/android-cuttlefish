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

#pragma once

// Legacy Ti50 emulator support for older 3-stage `ti50-emulator-kernel`
// bundles. This code is no longer used on any new standalone `ti50a-emulator`
// build and only exists to support older branches.

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class LegacyTi50Emulator : public vm_manager::VmmDependencyCommand {
 public:
  static Result<std::unique_ptr<LegacyTi50Emulator>> Create(
      const CuttlefishConfig::InstanceSpecific& instance,
      LogTeeCreator& log_tee);

  // CommandSource
  Result<std::vector<MonitorCommand>> Commands() override;

  // SetupFeature
  std::string Name() const override;
  bool Enabled() const override;

  // StatusCheckCommandSource
  Result<void> WaitForAvailability() override;

 private:
  LegacyTi50Emulator(const CuttlefishConfig::InstanceSpecific& instance,
                     LogTeeCreator& log_tee, Fd ctrl_sock);

  std::unordered_set<SetupFeature*> Dependencies() const override;
  Result<void> ResultSetup() override;

  const CuttlefishConfig::InstanceSpecific instance_;
  LogTeeCreator& log_tee_;
  Fd ctrl_sock_;
};

}  // namespace cuttlefish
