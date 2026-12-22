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

#include <unistd.h>

#include <utility>

#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/websocket_streamer/display_streamer.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/logging.h"

DEFINE_int32(server_fd, -1,
             "A listening socket fd that the operator connects to.");

namespace cuttlefish {
namespace {

int WebsocketStreamerMain() {
  const CuttlefishConfig* config = CuttlefishConfig::Get();
  if (!config) {
    LOG(ERROR) << "Unable to get the cuttlefish config";
    return 1;
  }
  if (FLAGS_server_fd < 0) {
    LOG(ERROR) << "Invalid --server_fd: " << FLAGS_server_fd;
    return 1;
  }
  const CuttlefishConfig::InstanceSpecific instance =
      config->ForDefaultInstance();
  SharedFD server_socket = SharedFD::Dup(FLAGS_server_fd);
  close(FLAGS_server_fd);
  if (!server_socket->IsOpen()) {
    LOG(ERROR) << "Unable to dup server fd: " << server_socket->StrError();
    return 1;
  }

  websocket_streamer::DisplayStreamer streamer(
      std::move(server_socket), instance.DisplayServerSocketPath());
  streamer.ServerLoop();
  return 1;
}

}  // namespace
}  // namespace cuttlefish

int main(int argc, char** argv) {
  cuttlefish::DefaultSubprocessLogging(argv);
  ::gflags::ParseCommandLineFlags(&argc, &argv, true);
  return cuttlefish::WebsocketStreamerMain();
}
