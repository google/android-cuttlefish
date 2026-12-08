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

#include "cuttlefish/host/libs/tracing/tracing_client.h"

#include <errno.h>
#include <stdint.h>
#include <sys/socket.h>  // IWYU pragma: keep
#include <sys/un.h>
#ifndef SOCK_NONBLOCK
#include <fcntl.h>
#endif

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/host/libs/tracing/tracing.pb.h"
#include "cuttlefish/host/libs/tracing/tracing_utils.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

std::unique_ptr<TracingClient> TracingClient::Create(
    const std::string& socket_path) {
  if (socket_path.empty()) {
    return nullptr;
  }

  if (socket_path.size() >= sizeof(sockaddr_un::sun_path)) {
    LOG(ERROR) << "Tracing socket path exceeds sun_path limit: " << socket_path;
    return nullptr;
  }

  int socket_type = SOCK_DGRAM;
#ifdef SOCK_CLOEXEC
  socket_type |= SOCK_CLOEXEC;
#endif
#ifdef SOCK_NONBLOCK
  socket_type |= SOCK_NONBLOCK;
#endif
  Result<Fd, int> socket =
      Fd::SocketLocalClient(socket_path, /*is_abstract=*/false, socket_type);
  if (!socket.has_value()) {
    LOG(ERROR) << "Failed to connect to tracing socket at " << socket_path
               << ": " << socket.error();
    return nullptr;
  }
#ifndef SOCK_NONBLOCK
  const int flags = socket->Fcntl(F_GETFL, 0);
  if (flags >= 0) {
    (void)socket->Fcntl(F_SETFL, flags | O_NONBLOCK);
  }
#endif

  return std::unique_ptr<TracingClient>(
      new TracingClient(SharedFD(std::move(*socket))));
}

std::unique_ptr<TracingClient> TracingClient::CreateFromEnv() {
  const std::optional<std::string> path = StringFromEnv(kTracingSocketPathEnv);
  if (!path.has_value() || path->empty()) {
    return nullptr;
  }
  return Create(*path);
}

TracingClient::TracingClient(SharedFD socket) : socket_(std::move(socket)) {}

void TracingClient::SendEventProto(const TraceEventProto& proto) {
  std::string buffer;
  if (!proto.SerializeToString(&buffer)) {
    LOG(ERROR) << "Failed to serialize TraceEventProto";
    return;
  }

  if (buffer.size() > kMaxTracePacketSize) {
    LOG(ERROR) << "Failed to send TraceEventProto: too large";
    return;
  }

  int send_flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
  send_flags |= MSG_NOSIGNAL;
#endif
  const Result<uint64_t, int> bytes_written =
      socket_->SendWithoutSettingErrno(buffer, send_flags);
  if (!bytes_written.has_value()) {
    const int err = *bytes_written.error();
    if (err == EAGAIN || err == EWOULDBLOCK) {
      VLOG(1) << "Dropped TraceEventProto: tracing socket queue full";
      return;
    }
    // Log non-transient failures once per client/process to avoid spamming.
    if (!error_logged_.exchange(true, std::memory_order_relaxed)) {
      LOG(ERROR) << "Failed to write TraceEventProto to socket: "
                 << bytes_written.error();
    }
    return;
  }
  if (*bytes_written != buffer.size() &&
      !error_logged_.exchange(true, std::memory_order_relaxed)) {
    LOG(ERROR) << "Short write sending TraceEventProto to socket: wrote "
               << *bytes_written << " of " << buffer.size() << " bytes";
  }
}

}  // namespace cuttlefish
