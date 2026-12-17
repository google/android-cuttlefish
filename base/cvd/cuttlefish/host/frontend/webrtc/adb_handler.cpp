/*
 * Copyright (C) 2019 The Android Open Source Project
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

#include "cuttlefish/host/frontend/webrtc/adb_handler.h"

#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include <functional>
#include <string>
#include <utility>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/fs/shared_select.h"
#include "cuttlefish/result/result_type.h"

using namespace android;

namespace cuttlefish {
namespace webrtc_streaming {

namespace {

SharedFD SetupAdbSocket(const std::string &adb_host_and_port) {
  auto colonPos = adb_host_and_port.find(':');
  if (colonPos == std::string::npos) {
    return SharedFD();
  }

  auto host = adb_host_and_port.substr(0, colonPos);

  const char *portString = adb_host_and_port.c_str() + colonPos + 1;
  char *end;
  unsigned long port = strtoul(portString, &end, 10);

  if (end == portString || *end != '\0' || port > 65535) {
    return SharedFD();
  }

  Result<Fd, int> local_client = Fd::SocketLocalClient(port, SOCK_STREAM);
  if (!local_client.has_value()) {
    LOG(WARNING) << "Failed to connect to ADB server socket (non-Android "
                    "guest?) Using /dev/null workaround."
                 << local_client.error();
    return Fd::Open("/dev/null", O_RDWR).value_or(Fd());
  }
  return std::move(*local_client);
}

}  // namespace

AdbHandler::AdbHandler(
    const std::string &adb_host_and_port,
    std::function<void(const uint8_t *, size_t)> send_to_client)
    : send_to_client_(send_to_client),
      adb_socket_(SetupAdbSocket(adb_host_and_port)),
      shutdown_(Fd::Event(0, 0).value_or(Fd()))
{
    std::thread loop([this]() { ReadLoop(); });
    read_thread_.swap(loop);
}


AdbHandler::~AdbHandler() {
    // Send a message to the looper to shut down.
    uint64_t v = 1;
    // TODO(schuffelen): Handle unused result
    (void)shutdown_->Write(&v, sizeof(v));
    // Shut down the socket as well.  Not srictly necessary.
    adb_socket_->Shutdown(SHUT_RDWR);
    read_thread_.join();
}

void AdbHandler::ReadLoop() {
  while (1) {
    uint8_t buffer[4096];

    read_set_.Set(shutdown_);
    read_set_.Set(adb_socket_);
    Select(&read_set_, nullptr, nullptr, nullptr);

    if (read_set_.IsSet(adb_socket_)) {
      Result<uint64_t> data_read = adb_socket_->Read(buffer, sizeof(buffer));
      if (!data_read.has_value()) {
        LOG(ERROR) << "Error on reading from ADB socket: "
                   << adb_socket_->StrError();
        break;
      }
      if (*data_read > 0) {
        send_to_client_(buffer, *data_read);
      }
    }

    if (read_set_.IsSet(shutdown_)) {
        LOG(INFO) << "AdbHandler is shutting down.";
        break;
    }
  }
}

void AdbHandler::handleMessage(const uint8_t *msg, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    Result<uint64_t> this_sent = adb_socket_->Write(&msg[sent], len - sent);
    if (!this_sent.has_value()) {
      LOG(ERROR) << "Error writing to adb socket: " << adb_socket_->StrError();
      return;
    }
    sent += *this_sent;
  }
}

}  // namespace webrtc_streaming
}  // namespace cuttlefish
