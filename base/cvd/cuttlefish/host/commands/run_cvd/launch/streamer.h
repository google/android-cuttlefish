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

#include <fruit/fruit.h>

#include <string>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/input_paths_provider.h"
#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"
#include "cuttlefish/host/commands/run_cvd/launch/sensors_socket_pair.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

std::vector<std::string> WebRtcDiagnostics(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance);

fruit::Component<fruit::Required<
    const CuttlefishConfig, KernelLogMonitor, InputPathsProvider,
    const CuttlefishConfig::InstanceSpecific, const CustomActionConfig,
    WebRtcController, const SensorsSocketPair>>
launchStreamerComponent();

}  // namespace cuttlefish
