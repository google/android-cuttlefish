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

#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator.h"

#include <memory>

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_current.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator_legacy.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/io/native_filesystem.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::unique_ptr<vm_manager::VmmDependencyCommand>> CreateTi50Emulator(
    const CuttlefishConfig::InstanceSpecific& instance,
    LogTeeCreator& log_tee) {
  NativeFilesystem fs;
  if (IsLegacyTi50Emulator(instance.ti50_emulator(), fs)) {
    return CF_EXPECT(LegacyTi50Emulator::Create(instance, log_tee));
  }
  return std::make_unique<Ti50Emulator>(instance, log_tee);
}

}  // namespace cuttlefish
