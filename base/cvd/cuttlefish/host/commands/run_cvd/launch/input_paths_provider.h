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

#include <string>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Paths to the unix domain sockets over which (virtio_) input events can be
// written to inject them into the VM and (virtio_) status updates can be read.
struct InputPaths {
  std::string rotary_device_path;
  std::string mouse_path;
  std::string gamepad_path;
  std::string keyboard_path;
  std::string switches_path;
  std::vector<std::string> touchscreen_paths;
  std::vector<std::string> touchpad_paths;
};

struct VhostInputDevicesResult {
  InputPaths paths;
  std::vector<MonitorCommand> commands;
};

Result<VhostInputDevicesResult> VhostInputDevicesCommands(
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee);

}  // namespace cuttlefish
