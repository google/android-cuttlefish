/*
 * Copyright (C) 2018 The Android Open Source Project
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

#include "cuttlefish/host/libs/vm_manager/create_vm_manager.h"

#include <memory>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/vm_manager/crosvm_manager.h"
#include "cuttlefish/host/libs/vm_manager/gem5_manager.h"
#include "cuttlefish/host/libs/vm_manager/qemu_manager.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"

namespace cuttlefish {
namespace vm_manager {

std::unique_ptr<VmManager> GetVmManager(VmmMode vmm_mode, Arch arch) {
  switch (vmm_mode) {
    case VmmMode::kCrosvm:
      return std::make_unique<CrosvmManager>();
    case VmmMode::kQemu:
      return std::make_unique<QemuManager>(arch);
    case VmmMode::kGem5:
      return std::make_unique<Gem5Manager>(arch);
    case VmmMode::kUnknown:
      LOG(ERROR) << "Invalid VM manager: " << vmm_mode;
      return {};
  }
}

}  // namespace vm_manager
}  // namespace cuttlefish
