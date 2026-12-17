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

#include "cuttlefish/host/frontend/webrtc/bluetooth_handler.h"

#include <unistd.h>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/fd.h"

using namespace android;

namespace cuttlefish {
namespace webrtc_streaming {

BluetoothHandler::BluetoothHandler(
    const int rootCanalTestPort,
    std::function<void(const uint8_t*, size_t)> send_to_client)
    : send_to_client_(send_to_client),
      rootcanal_socket_(
          Fd::SocketLocalClient(rootCanalTestPort, SOCK_STREAM).value_or(Fd())),
      shutdown_(Fd::Event(0, 0).value_or(Fd())) {
  std::thread loop([this]() { ReadLoop(); });
  read_thread_.swap(loop);
}

BluetoothHandler::~BluetoothHandler() {
  // Send a message to the looper to shut down.
  uint64_t v = 1;
  // TODO(schuffelen): Handle unused result
  (void)shutdown_->Write(&v, sizeof(v));
  // Shut down the socket as well.  Not strictly necessary.
  rootcanal_socket_->Shutdown(SHUT_RDWR);
  read_thread_.join();
}

void BluetoothHandler::ReadLoop() {
  while (1) {
    uint8_t buffer[4096];

    read_set_.Set(shutdown_);
    read_set_.Set(rootcanal_socket_);
    Select(&read_set_, nullptr, nullptr, nullptr);

    if (read_set_.IsSet(rootcanal_socket_)) {
      Result<uint64_t> data_read =
          rootcanal_socket_->Read(buffer, sizeof(buffer));
      if (!data_read.has_value()) {
        PLOG(ERROR) << "Error on reading from RootCanal socket.";
        break;
      }
      if (*data_read > 0) {
        send_to_client_(buffer, *data_read);
      }
    }

    if (read_set_.IsSet(shutdown_)) {
      LOG(INFO) << "BluetoothHandler is shutting down.";
      break;
    }
  }
}

void BluetoothHandler::handleMessage(const uint8_t *msg, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    Result<uint64_t> this_sent =
        rootcanal_socket_->Write(&msg[sent], len - sent);
    if (!this_sent.has_value()) {
      PLOG(ERROR) << "Error writing to rootcanal socket.";
      return;
    }
    sent += *this_sent;
  }
}

}  // namespace webrtc_streaming
}  // namespace cuttlefish
