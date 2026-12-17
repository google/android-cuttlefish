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

#include <signal.h>

#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/socket2socket_proxy.h"
#include "cuttlefish/host/libs/config/logging.h"
#include "cuttlefish/result/result_type.h"

DEFINE_int32(server_port, 8443, "The port for the proxy server");
DEFINE_int32(operator_port, 1443, "The port of the operator server to proxy");

cuttlefish::Fd OpenConnection() {
  cuttlefish::Result<cuttlefish::Fd, int> conn =
      cuttlefish::Fd::SocketLocalClient(FLAGS_operator_port, SOCK_STREAM);
  if (!conn.has_value()) {
    LOG(ERROR) << "Failed to connect to operator: " << conn.error();
    return cuttlefish::Fd();
  }
  return std::move(*conn);
}

int main(int argc, char** argv) {
  cuttlefish::DefaultSubprocessLogging(argv);
  ::gflags::ParseCommandLineFlags(&argc, &argv, true);

  cuttlefish::Result<cuttlefish::Fd, int> server =
      cuttlefish::Fd::SocketLocalServer(FLAGS_server_port, SOCK_STREAM);
  CHECK(server.has_value())
      << "Error Creating proxy server: " << server.error();

  signal(SIGPIPE, SIG_IGN);

  cuttlefish::Proxy(std::move(*server), OpenConnection);

  return 0;
}
