//
// Copyright (C) 2022 The Android Open Source Project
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

#include "cuttlefish/host/commands/socket_vsock_proxy/client.h"

#include <chrono>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace socket_proxy {
namespace {

bool IsIpv6(const std::string& address) {
  return address.find(':') != std::string::npos;
}

Result<Fd, int> StartIpv4(const std::string& host, int port,
                          std::chrono::seconds timeout) {
  return CF_EXPECT(Fd::SocketClient(host, port, SOCK_STREAM, timeout));
}

SharedFD StartIpv6(const std::string& host, int port,
                   std::chrono::seconds timeout) {
  const std::vector<absl::string_view> host_parsed =
      absl::StrSplit(host, '%', absl::SkipEmpty());
  const auto host_interface_tokens_count = host_parsed.size();

  CHECK(host_interface_tokens_count == 1 || host_interface_tokens_count == 2)
      << "Cannot parse passed host " << host
      << " to extract the network interface separated by %";

  absl::string_view host_name;
  absl::string_view interface_name;
  if (host_parsed.size() == 2) {
    host_name = host_parsed[0];
    interface_name = host_parsed[1];
  } else {
    host_name = host;
  }

  return SharedFD::Socket6Client(std::string(host_name),
                                 std::string(interface_name), port, SOCK_STREAM,
                                 timeout);
}

}  // namespace

TcpClient::TcpClient(std::string host, int port, std::chrono::seconds timeout)
    : host_(std::move(host)), port_(port), timeout_(timeout) {}

SharedFD TcpClient::Start() {
  if (!IsIpv6(host_)) {
    Result<Fd, int> client = StartIpv4(host_, port_, timeout_);
    if (client.has_value()) {
      last_failure_reason_ = 0;
      VLOG(0) << "Connected to socket:" << host_ << ":" << port_;
      return std::move(*client);
    }
    // Don't log if the previous connection failed with the same error
    if (last_failure_reason_ != *client.error()) {
      last_failure_reason_ = *client.error();
      LOG(ERROR) << "Unable to connect to tcp server: " << client.error();
    }
    return SharedFD();
  }

  SharedFD client = StartIpv6(host_, port_, timeout_);

  if (client->IsOpen()) {
    last_failure_reason_ = 0;
    VLOG(0) << "Connected to socket:" << host_ << ":" << port_;
    return client;
  } else {
    // Don't log if the previous connection failed with the same error
    if (last_failure_reason_ != client->GetErrno()) {
      last_failure_reason_ = client->GetErrno();
      LOG(ERROR) << "Unable to connect to tcp server: " << client->StrError();
    }
  }

  return client;
}

std::string TcpClient::Describe() const {
  return fmt::format("tcp: {}:{}", host_, port_);
}

VsockClient::VsockClient(int id, int port, bool vhost_user_vsock)
    : id_(id), port_(port), vhost_user_vsock_(vhost_user_vsock) {}

SharedFD VsockClient::Start() {
  auto vsock_socket =
      SharedFD::VsockClient(id_, port_, SOCK_STREAM, vhost_user_vsock_);

  if (vsock_socket->IsOpen()) {
    last_failure_reason_ = 0;
    VLOG(0) << "Connected to vsock:" << id_ << ":" << port_;
  } else {
    // Don't log if the previous connection failed with the same error
    if (last_failure_reason_ != vsock_socket->GetErrno()) {
      last_failure_reason_ = vsock_socket->GetErrno();
      LOG(ERROR) << "Unable to connect to vsock server: "
                 << vsock_socket->StrError();
    }
  }
  return vsock_socket;
}

std::string VsockClient::Describe() const {
  return fmt::format("vsock: {}:{} vhost_user: {}", id_, port_,
                     vhost_user_vsock_);
}

}  // namespace socket_proxy
}  // namespace cuttlefish
