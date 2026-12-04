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

#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_current.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator_legacy.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/io/native_filesystem.h"

namespace cuttlefish {

fruit::Component<fruit::Required<const CuttlefishConfig, LogTeeCreator,
                                 const CuttlefishConfig::InstanceSpecific>>
Ti50EmulatorComponent(const CuttlefishConfig::InstanceSpecific* instance) {
  NativeFilesystem fs;
  if (instance != nullptr &&
      IsLegacyTi50Emulator(instance->ti50_emulator(), fs)) {
    return fruit::createComponent()
        .addMultibinding<vm_manager::VmmDependencyCommand, LegacyTi50Emulator>()
        .addMultibinding<CommandSource, LegacyTi50Emulator>()
        .addMultibinding<SetupFeature, LegacyTi50Emulator>();
  } else {
    return fruit::createComponent()
        .addMultibinding<vm_manager::VmmDependencyCommand, Ti50Emulator>()
        .addMultibinding<CommandSource, Ti50Emulator>()
        .addMultibinding<SetupFeature, Ti50Emulator>();
  }
}

}  // namespace cuttlefish
