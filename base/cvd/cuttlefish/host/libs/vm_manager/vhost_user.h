/*
 * Copyright (C) 2024 The Android Open Source Project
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

#include "absl/strings/string_view.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace vm_manager {

struct VhostUserDeviceCommands {
  Command device_cmd;
  Command device_logs_cmd;
  std::string socket_path;
};

Result<VhostUserDeviceCommands> VhostUserBlockDevice(
    const CuttlefishConfig& config, int num, absl::string_view disk_path);

Result<VhostUserDeviceCommands> VhostUserNetDevice(
    const CuttlefishConfig& config, const std::string& name,
    const std::string& ipaddr, int prefixlen, const std::string& gateway,
    const std::string& dns);

}  // namespace vm_manager
}  // namespace cuttlefish
