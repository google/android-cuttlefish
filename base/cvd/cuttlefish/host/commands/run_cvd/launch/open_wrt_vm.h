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

#pragma once

#include <functional>
#include <string_view>
#include <vector>

#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/host/libs/vm_manager/crosvm_builder.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

struct OpenWrtVmOptions {
  std::string_view snapshot_suffix;
  int reset_exit_code = 32;
  std::string_view control_socket_name;
  std::string_view overlay_disk_name;
  std::string_view boot_log_name;
  std::string_view console_log_name;
  std::string_view log_tee_name;
  std::function<Result<void>(CrosvmBuilder&)> configure_vm;
};

Result<std::vector<MonitorCommand>> BuildOpenWrtCrosvmVm(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    const OpenWrtVmOptions& options);

}  // namespace cuttlefish
