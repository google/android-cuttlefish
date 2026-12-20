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

#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class KernelLogMonitor {
 public:
  static Result<KernelLogMonitor> Create(
      const CuttlefishConfig::InstanceSpecific& instance);

  KernelLogMonitor(KernelLogMonitor&&) = default;
  KernelLogMonitor& operator=(KernelLogMonitor&&) = default;
  KernelLogMonitor(const KernelLogMonitor&) = delete;
  KernelLogMonitor& operator=(const KernelLogMonitor&) = delete;

  Result<SharedFD> CreateSubscriberPipe();
  MonitorCommand BuildCommand() &&;

 private:
  explicit KernelLogMonitor(SharedFD fifo);

  SharedFD fifo_;
  std::vector<SharedFD> event_pipe_write_ends_;
};

}  // namespace cuttlefish
