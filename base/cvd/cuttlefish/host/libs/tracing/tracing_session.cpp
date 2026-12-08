/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include "cuttlefish/host/libs/tracing/tracing_session.h"

#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"

#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/known_paths.h"
#ifdef __linux__
#include "cuttlefish/common/libs/utils/wait_for_file.h"
#endif
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/tracing/tracing_state.h"
#include "cuttlefish/host/libs/tracing/tracing_utils.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<std::unique_ptr<TracingSession>> TracingSession::StartBlocking(
    const absl::Duration timeout) {
#ifndef __linux__
  (void)timeout;
  return CF_ERR("Tracing is only supported on Linux.");
#else
  const std::optional<std::string> existing_socket_path_opt =
      StringFromEnv(kTracingSocketPathEnv);
  CF_EXPECT(!existing_socket_path_opt,
            "An existing tracing session is already active.");

  const std::string socket_path =
      absl::StrCat(TempDir(), "/cf_tracing_", GetProcessId(), ".sock");

  SubprocessStopper stop_forwarder =
      KillSubprocessFallback([](Subprocess* proc) {
        if (!proc->SendSignal(SIGTERM).has_value()) {
          LOG(ERROR) << "Failed to request tracing to stop.";
          return StopperResult::kFailure;
        }
        if (!proc->Wait(WEXITED).has_value()) {
          LOG(ERROR) << "Failed to wait for tracing to stop.";
          return StopperResult::kFailure;
        }
        return StopperResult::kSuccess;
      });

  Subprocess server_subprocess =
      Command(HostBinaryPath("tracing_forwarder"), std::move(stop_forwarder))
          .AddEnvironmentVariable(kTracingSocketPathEnv, socket_path)
          .Start();
  CF_EXPECT(server_subprocess.Started(), "Failed to start tracing_forwarder.");

  absl::Cleanup cleanup = [&server_subprocess, &socket_path]() {
    // Kill immediately rather than waiting on SIGTERM during failed startup.
    KillSubprocess(&server_subprocess);
    unlink(socket_path.c_str());
  };

  CF_EXPECT(WaitForFile(socket_path, absl::ToInt64Seconds(timeout)),
            "Timed out after "
                << absl::FormatDuration(timeout)
                << " waiting for the tracing forwarder to start.");

  CF_EXPECT_EQ(setenv(kTracingSocketPathEnv, socket_path.c_str(), 1), 0,
               "Failed to set tracing environment variable");

  TracingState::Get().Connect(socket_path);
  std::move(cleanup).Cancel();

  return std::unique_ptr<TracingSession>(
      new TracingSession(socket_path, std::move(server_subprocess)));
#endif
}

TracingSession::TracingSession(std::string socket_path, Subprocess server)
    : socket_path_(std::move(socket_path)),
      server_subprocess_(std::move(server)) {}

TracingSession::~TracingSession() {
#ifdef __linux__
  TracingState::Get().Disconnect();

  if (server_subprocess_.Started()) {
    const StopperResult stop_result = server_subprocess_.Stop();
    if (stop_result != StopperResult::kSuccess) {
      LOG(ERROR) << "Failed to cleanly stop tracing.";
    }
  }

  unlink(socket_path_.c_str());
  unsetenv(kTracingSocketPathEnv);
#endif
}

}  // namespace cuttlefish
