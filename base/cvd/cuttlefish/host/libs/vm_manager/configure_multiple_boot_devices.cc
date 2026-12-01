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

#include "cuttlefish/host/libs/vm_manager/configure_multiple_boot_devices.h"

#include <iomanip>
#include <ios>
#include <sstream>
#include <string>
#include <unordered_map>

#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace vm_manager {

Result<std::unordered_map<std::string, std::string>>
ConfigureMultipleBootDevices(const std::string& pci_path, int disk_pci_offset,
                             int num_disks) {
  int num_boot_devices = (num_disks < VmManager::kDefaultNumBootDevices)
                             ? num_disks
                             : VmManager::kDefaultNumBootDevices;
  std::string boot_devices_prop_val = "";
  for (int i = 0; i < num_boot_devices; i++) {
    std::stringstream stream;
    stream << std::setfill('0') << std::setw(2) << std::hex
           << disk_pci_offset + i;
    boot_devices_prop_val += pci_path + stream.str() + ".0,";
  }
  boot_devices_prop_val.pop_back();
  return {{{"androidboot.boot_devices", boot_devices_prop_val}}};
}

}  // namespace vm_manager
}  // namespace cuttlefish
