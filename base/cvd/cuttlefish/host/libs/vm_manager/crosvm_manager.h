/*
 * Copyright (C) 2019 The Android Open Source Project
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
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace vm_manager {

// Starts a guest VM with crosvm. It requires the host package to support the
// qemu-cli capability (for network only).
class CrosvmManager : public VmManager {
 public:
  static std::string name() { return "crosvm"; }
  virtual ~CrosvmManager() = default;

  bool IsSupported() override;

  Result<std::unordered_map<std::string, std::string>> ConfigureGraphics(
      const CuttlefishConfig::InstanceSpecific& instance) override;

  Result<std::unordered_map<std::string, std::string>> ConfigureBootDevices(
      const CuttlefishConfig::InstanceSpecific& instance) override;

  Result<std::vector<MonitorCommand>> StartCommands(
      const CuttlefishConfig& config, const AdbConfig& adb_config,
      std::vector<VmmDependencyCommand*>& dependencyCommands) override;

  Result<bool> WaitForRestoreComplete(SharedFD stop_fd) const override;

 private:
  static constexpr int kCrosvmVmResetExitCode = 32;
};

}  // namespace vm_manager
}  // namespace cuttlefish
