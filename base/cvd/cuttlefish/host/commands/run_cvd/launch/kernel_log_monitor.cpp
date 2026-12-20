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

#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"

#include <stddef.h>

#include <string>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config_paths.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

KernelLogMonitor::KernelLogMonitor(SharedFD fifo) : fifo_(std::move(fifo)) {}

Result<KernelLogMonitor> KernelLogMonitor::Create(
    const CuttlefishConfig::InstanceSpecific& instance) {
  const std::string log_name = KernelLogPipeName(instance);
  // Open the pipe here (from the launcher) to ensure the pipe is not deleted
  // due to the usage counters in the kernel reaching zero. If this is not
  // done and the kernel_log_monitor crashes for some reason the VMM may get
  // SIGPIPE.
  SharedFD fifo = CF_EXPECT(Fd::Fifo(log_name, 0600));
  return KernelLogMonitor(std::move(fifo));
}

Result<SharedFD> KernelLogMonitor::CreateSubscriberPipe() {
  CF_EXPECT(fifo_->IsOpen(),
            "KernelLogMonitor command has already been built or moved from");
  SharedFD event_pipe_read_end;
  SharedFD event_pipe_write_end;
  CF_EXPECT(SharedFD::Pipe(&event_pipe_read_end, &event_pipe_write_end),
            "Failed creating kernel log pipe: " << StrError());
  event_pipe_write_ends_.push_back(std::move(event_pipe_write_end));
  return event_pipe_read_end;
}

MonitorCommand KernelLogMonitor::BuildCommand() && {
  Command command(KernelLogMonitorBinary());
  command.AddParameter("-log_pipe_fd=", std::move(fifo_));

  if (!event_pipe_write_ends_.empty()) {
    command.AddParameter("-subscriber_fds=");
    for (size_t i = 0; i < event_pipe_write_ends_.size(); i++) {
      if (i > 0) {
        command.AppendToLastParameter(",");
      }
      command.AppendToLastParameter(event_pipe_write_ends_[i]);
    }
    event_pipe_write_ends_.clear();
  }
  return MonitorCommand(std::move(command));
}

}  // namespace cuttlefish
