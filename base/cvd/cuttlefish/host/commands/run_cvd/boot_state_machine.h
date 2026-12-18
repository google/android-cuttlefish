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

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/command_util/runner/defs.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<SharedFD> ProcessLeader(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance);

// Maintains the state of the boot process, once a final state is reached
// (success or failure) it sends the appropriate exit code to the foreground
// launcher process.
class CvdBootStateMachine {
 public:
  static Result<std::unique_ptr<CvdBootStateMachine>> Start(
      const CuttlefishConfig& config,
      const CuttlefishConfig::InstanceSpecific& instance,
      SharedFD fg_launcher_pipe, SharedFD boot_events_pipe,
      const vm_manager::VmManager& vm_manager);

  ~CvdBootStateMachine();

  CvdBootStateMachine(const CvdBootStateMachine&) = delete;
  CvdBootStateMachine& operator=(const CvdBootStateMachine&) = delete;

 private:
  CvdBootStateMachine(const CuttlefishConfig& config,
                      const CuttlefishConfig::InstanceSpecific& instance,
                      SharedFD fg_launcher_pipe,
                      const vm_manager::VmManager& vm_manager);

  Result<void> InitializeAndStart(SharedFD boot_events_pipe);
  void CancelTimeout();
  void ThreadLoop(SharedFD boot_events_pipe, SharedFD restore_complete_pipe);
  void TimeoutThreadLoop();
  bool ShouldDisableTimeout() const;
  void DrainBootEventPipe(SharedFD boot_events_pipe);
  bool OnBootEvtReceived(SharedFD boot_events_pipe);
  bool BootCompleted() const;
  bool BootFailed() const;
  void SendExitCode(RunnerExitCodes exit_code, SharedFD fd);
  bool MaybeWriteNotification();

  const CuttlefishConfig& config_;
  SharedFD fg_launcher_pipe_;
  const vm_manager::VmManager& vm_manager_;
  const CuttlefishConfig::InstanceSpecific instance_;

  std::thread boot_event_handler_;
  std::thread restore_complete_handler_;
  std::thread timeout_thread_;
  std::mutex timeout_mutex_;
  std::condition_variable timeout_cv_;
  bool timeout_done_ = false;
  SharedFD restore_complete_stop_write_;
  SharedFD reboot_notification_;
  SharedFD interrupt_fd_read_;
  SharedFD interrupt_fd_write_;
  int state_;
  static const int kBootStarted = 0;
  static const int kGuestBootCompleted = 1 << 0;
  static const int kGuestBootFailed = 1 << 1;
};

}  // namespace cuttlefish
