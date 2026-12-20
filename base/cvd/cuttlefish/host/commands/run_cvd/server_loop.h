/*
 * Copyright (C) 2021 The Android Open Source Project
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

#include <memory>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/snapshot_control_files.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class ServerLoop {
 public:
  static Result<std::unique_ptr<ServerLoop>> Create(
      const CuttlefishConfig& config,
      const CuttlefishConfig::InstanceSpecific& instance,
      const SnapshotControlFiles& snapshot_control_files,
      WebRtcController& webrtc_controller);

  virtual ~ServerLoop();
  virtual Result<void> Run(std::vector<MonitorCommand> commands) = 0;
};

}  // namespace cuttlefish
