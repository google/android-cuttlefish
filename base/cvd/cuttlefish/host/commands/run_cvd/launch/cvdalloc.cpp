//
// Copyright (C) 2025 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/cvdalloc.h"

#include <sys/socket.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/cvdalloc/privilege.h"
#include "cuttlefish/host/commands/cvdalloc/sem.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/posix/stat.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

constexpr std::chrono::seconds kCvdAllocateTimeout = std::chrono::seconds(30);
constexpr std::chrono::seconds kCvdTeardownTimeout = std::chrono::seconds(30);

enum class CvdallocStatus { kUnknown = 0, kAvailable, kFailed };

Cvdalloc::Cvdalloc(const CuttlefishConfig::InstanceSpecific& instance,
                   SharedFD socket, SharedFD their_socket)
    : instance_(instance),
      socket_(std::move(socket)),
      their_socket_(std::move(their_socket)),
      status_(CvdallocStatus::kUnknown) {}

Result<std::unique_ptr<Cvdalloc>> Cvdalloc::Create(
    const CuttlefishConfig::InstanceSpecific& instance) {
  SharedFD socket;
  SharedFD their_socket;
  if (instance.use_cvdalloc()) {
    std::pair<SharedFD, SharedFD> p =
        CF_EXPECT(SharedFD::SocketPair(AF_LOCAL, SOCK_STREAM, 0));
    socket = std::move(p.first);
    their_socket = std::move(p.second);
  }
  return std::unique_ptr<Cvdalloc>(
      new Cvdalloc(instance, std::move(socket), std::move(their_socket)));
}

Result<std::vector<MonitorCommand>> Cvdalloc::Commands() {
  if (!Enabled()) {
    return {};
  }
  const std::string path = CvdallocBinary();
  CF_EXPECT(BinaryIsValid(path));
  auto nice_stop = [this]() { return Stop(); };

  Command cmd(path, KillSubprocessFallback(nice_stop));
  cmd.AddParameter("--id=", instance_.id());
  cmd.AddParameter("--socket=", their_socket_);
  std::vector<MonitorCommand> commands;
  commands.emplace_back(std::move(cmd));
  return commands;
}

std::string Cvdalloc::Name() const { return "Cvdalloc"; }

bool Cvdalloc::Enabled() const { return instance_.use_cvdalloc(); }

std::unordered_set<SetupFeature*> Cvdalloc::Dependencies() const { return {}; }

Result<void> Cvdalloc::WaitForAvailability() {
  std::lock_guard<std::mutex> lock(availability_mutex_);
  CF_EXPECT(status_ != CvdallocStatus::kFailed);
  if (status_ == CvdallocStatus::kUnknown) {
    LOG(INFO) << "cvdalloc (run_cvd): waiting to finish allocation.";
    status_ = CvdallocStatus::kFailed;
    CF_EXPECT(cvdalloc::Wait(socket_, kCvdAllocateTimeout),
              "cvdalloc (run_cvd): Wait failed");
    LOG(INFO) << "cvdalloc (run_cvd): allocation is done.";
    status_ = CvdallocStatus::kAvailable;
  }

  return {};
}

Result<void> Cvdalloc::ResultSetup() { return {}; }

Result<void> Cvdalloc::BinaryIsValid(absl::string_view path) {
  CF_EXPECT(Stat(path));
  CF_EXPECT(ValidateCvdallocBinary(path));
  return {};
}

StopperResult Cvdalloc::Stop() {
  LOG(INFO) << "cvdalloc (run_cvd): stop requested; teardown started";
  if (!cvdalloc::Post(socket_).has_value()) {
    LOG(INFO) << "cvdalloc (run_cvd): stop failed: couldn't Post";
    return StopperResult::kFailure;
  }

  if (!cvdalloc::Wait(socket_, kCvdTeardownTimeout).has_value()) {
    LOG(INFO) << "cvdalloc (run_cvd): stop failed: couldn't Wait";
    return StopperResult::kFailure;
  }

  LOG(INFO) << "cvdalloc (run_cvd): teardown completed";
  return StopperResult::kSuccess;
}

}  // namespace cuttlefish
