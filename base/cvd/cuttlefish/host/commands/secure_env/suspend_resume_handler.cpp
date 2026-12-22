//
// Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/secure_env/suspend_resume_handler.h"

#include <stdint.h>

#include <thread>
#include <utility>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/command_util/runner/defs.h"
#include "cuttlefish/host/libs/command_util/runner/run_cvd.pb.h"
#include "cuttlefish/host/libs/command_util/util.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

Result<void> WriteSuspendRequest(const SharedFD& socket) {
  const SnapshotSocketMessage suspend_request = SnapshotSocketMessage::kSuspend;
  uint64_t written =
      CF_EXPECT(socket->Write(&suspend_request, sizeof(suspend_request)));
  CF_EXPECT_EQ(sizeof(suspend_request), written,
               "socket write failed: " << socket->StrError());
  return {};
}

Result<void> ReadSuspendAck(const SharedFD& socket) {
  SnapshotSocketMessage ack_response;
  uint64_t data_read =
      CF_EXPECT(socket->Read(&ack_response, sizeof(ack_response)).value_or(0));
  CF_EXPECT_EQ(sizeof(ack_response), data_read,
               "socket read failed: " << socket->StrError());
  CF_EXPECT_EQ(SnapshotSocketMessage::kSuspendAck, ack_response);
  return {};
}

Result<void> WriteResumeRequest(const SharedFD& socket) {
  const SnapshotSocketMessage resume_request = SnapshotSocketMessage::kResume;
  uint64_t written =
      CF_EXPECT(socket->Write(&resume_request, sizeof(resume_request)));
  CF_EXPECT_EQ(sizeof(resume_request), written,
               "socket write failed: " << socket->StrError());
  return {};
}

}  // namespace

SnapshotCommandHandler::~SnapshotCommandHandler() { Join(); }

void SnapshotCommandHandler::Join() {
  if (handler_thread_.joinable()) {
    handler_thread_.join();
  }
}

SnapshotCommandHandler::SnapshotCommandHandler(SharedFD channel_to_run_cvd,
                                               SnapshotSockets snapshot_sockets)
    : channel_to_run_cvd_(channel_to_run_cvd),
      snapshot_sockets_(std::move(snapshot_sockets)) {
  handler_thread_ = std::thread([this]() {
    while (true) {
      auto result = SuspendResumeHandler();
      if (!result.has_value()) {
        LOG(ERROR) << result.error();
        return;
      }
    }
  });
}

Result<void> SnapshotCommandHandler::SuspendResumeHandler() {
  using ActionsCase =
      ::cuttlefish::run_cvd::ExtendedLauncherAction::ActionsCase;

  auto launcher_action_opt =
      CF_EXPECT(ReadLauncherActionFromFd(channel_to_run_cvd_),
                "Failed to read LauncherAction from run_cvd");
  auto launcher_action = CF_EXPECT(std::move(launcher_action_opt),
                                   "Channel to run_cvd closed unexpectedly");
  CF_EXPECT(launcher_action.action == LauncherAction::kExtended);

  switch (launcher_action.extended_action.actions_case()) {
    case ActionsCase::kSuspend: {
      VLOG(0) << "Handling suspended...";
      // Request all worker threads to suspend.
      CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.rust));
      CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.keymaster));
      CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.gatekeeper));
      CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.oemlock));
      if (snapshot_sockets_.jcardsim.has_value()) {
        CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.jcardsim.value()));
      }
      if (snapshot_sockets_.weaver.has_value()) {
        CF_EXPECT(WriteSuspendRequest(snapshot_sockets_.weaver.value()));
      }
      // Wait for ACKs from worker threads.
      CF_EXPECT(ReadSuspendAck(snapshot_sockets_.rust));
      CF_EXPECT(ReadSuspendAck(snapshot_sockets_.keymaster));
      CF_EXPECT(ReadSuspendAck(snapshot_sockets_.gatekeeper));
      CF_EXPECT(ReadSuspendAck(snapshot_sockets_.oemlock));
      if (snapshot_sockets_.jcardsim.has_value()) {
        CF_EXPECT(ReadSuspendAck(snapshot_sockets_.jcardsim.value()));
      }
      if (snapshot_sockets_.weaver.has_value()) {
        CF_EXPECT(ReadSuspendAck(snapshot_sockets_.weaver.value()));
      }
      // Write response to run_cvd.
      auto response = LauncherResponse::kSuccess;
      const uint64_t n_written =
          CF_EXPECT(channel_to_run_cvd_->Write(&response, sizeof(response)));
      CF_EXPECT_EQ(sizeof(response), n_written);
      return {};
    };
    case ActionsCase::kResume: {
      VLOG(0) << "Handling resume...";
      // Request all worker threads to resume.
      CF_EXPECT(WriteResumeRequest(snapshot_sockets_.rust));
      CF_EXPECT(WriteResumeRequest(snapshot_sockets_.keymaster));
      CF_EXPECT(WriteResumeRequest(snapshot_sockets_.gatekeeper));
      CF_EXPECT(WriteResumeRequest(snapshot_sockets_.oemlock));
      if (snapshot_sockets_.jcardsim.has_value()) {
        CF_EXPECT(WriteResumeRequest(snapshot_sockets_.jcardsim.value()));
      }
      if (snapshot_sockets_.weaver.has_value()) {
        CF_EXPECT(WriteResumeRequest(snapshot_sockets_.weaver.value()));
      }
      // Write response to run_cvd.
      auto response = LauncherResponse::kSuccess;
      const uint64_t n_written =
          CF_EXPECT(channel_to_run_cvd_->Write(&response, sizeof(response)));
      CF_EXPECT_EQ(sizeof(response), n_written);
      return {};
    };
    default:
      return CF_ERR("Unsupported run_cvd snapshot command.");
  }
}

}  // namespace cuttlefish
