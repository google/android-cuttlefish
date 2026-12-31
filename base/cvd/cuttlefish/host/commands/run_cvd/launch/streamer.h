//
// Copyright (C) 2019 The Android Open Source Project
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

#include <optional>
#include <string>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/run_cvd/launch/input_paths_provider.h"
#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"
#include "cuttlefish/host/commands/run_cvd/launch/sensors_socket_pair.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class StreamerSockets {
 public:
  static Result<std::optional<StreamerSockets>> Create(
      const CuttlefishConfig& config,
      const CuttlefishConfig::InstanceSpecific& instance,
      InputPaths input_paths);

  void AppendCommandArguments(
      const CuttlefishConfig::InstanceSpecific& instance, Command& cmd) const;

  SharedFD frames_server() const { return frames_server_; }
  SharedFD display_server() const { return display_server_; }
  SharedFD websocket_display_server() const {
    return websocket_display_server_;
  }

 private:
  StreamerSockets(InputPaths input_paths, SharedFD frames_server,
                  SharedFD display_server, SharedFD websocket_display_server,
                  SharedFD audio_server);

  InputPaths input_paths_;
  SharedFD frames_server_;
  SharedFD display_server_;
  SharedFD websocket_display_server_;
  SharedFD audio_server_;
};

std::vector<std::string> WebRtcDiagnostics(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance);

Result<std::vector<MonitorCommand>> WebRtcServerCommands(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const StreamerSockets& sockets, KernelLogMonitor& kernel_log_monitor,
    const CustomActionConfig& custom_action_config,
    WebRtcController& webrtc_controller,
    const SensorsSocketPair& sensors_socket_pair);

}  // namespace cuttlefish
