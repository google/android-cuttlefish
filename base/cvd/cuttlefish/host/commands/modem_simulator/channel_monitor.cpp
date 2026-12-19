
//
// Copyright (C) 2020 The Android Open Source Project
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

#include "cuttlefish/host/commands/modem_simulator/channel_monitor.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_replace.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/fs/shared_select.h"
#include "cuttlefish/host/commands/modem_simulator/client.h"
#include "cuttlefish/host/commands/modem_simulator/virtual_modem_simulator.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

constexpr int32_t kMaxCommandLength = 4096;

ChannelMonitor::ChannelMonitor(VirtualModemSimulator& modem, SharedFD server)
    : modem_(modem), server_(std::move(server)) {
  if (!SharedFD::Pipe(&read_pipe_, &write_pipe_)) {
    LOG(ERROR) << "Unable to create pipe, ignore";
  }

  if (server_->IsOpen()) {
    monitor_thread_ = std::thread([this]() { MonitorLoop(); });
  }
}

ClientId ChannelMonitor::SetRemoteClient(SharedFD client, bool is_accepted) {
  auto remote_client = std::make_unique<Client>(client, Client::REMOTE);
  auto id = remote_client->Id();

  if (is_accepted) {
    // There may be new data from remote client before select.
    remote_client->first_read_command_ = true;
    ReadCommand(*remote_client);
  }

  if (remote_client->client_read_fd_->IsOpen() &&
      remote_client->client_write_fd_->IsOpen()) {
    remote_client->first_read_command_ = false;
    remote_clients_.push_back(std::move(remote_client));
    VLOG(0) << "added one remote client";
  }

  // Trigger monitor loop
  if (write_pipe_->IsOpen()) {
    // TODO(schuffelen): Handle unused result
    Result<uint64_t> unused = write_pipe_->Write("OK", sizeof("OK"));
  } else {
    LOG(ERROR) << "Pipe created fail, can't trigger monitor loop";
  }
  return id;
}

void ChannelMonitor::AcceptIncomingConnection() {
  SharedFD client_fd = Fd::Accept(*server_).value_or(Fd());
  if (!client_fd->IsOpen()) {
    LOG(ERROR) << "Error accepting connection on socket: "
               << client_fd->StrError();
  } else {
    auto client = std::make_unique<Client>(client_fd);
    VLOG(0) << "added one RIL client";
    clients_.push_back(std::move(client));
    if (clients_.size() == 1) {
      // The first connected client default to be the unsolicited commands
      // channel
      modem_.OnFirstClientConnected();
    }
  }
}

void ChannelMonitor::ReadCommand(Client& client) {
  char buffer[kMaxCommandLength];
  Result<uint64_t> bytes_read =
      client.client_read_fd_->Read(buffer, kMaxCommandLength);
  if (bytes_read.value_or(0) == 0) {
    if (errno == EAGAIN && client.type == Client::REMOTE &&
        client.first_read_command_) {
      LOG(ERROR) << "After read 'REM' from remote client, and before select "
                    "no new data come.";
      return;
    }
    VLOG(0) << "Error reading from client fd: "
            << client.client_read_fd_->StrError();
    client.client_read_fd_->Close();  // Ignore errors here
    client.client_write_fd_->Close();
    // Erase client from the vector clients
    client.is_valid = false;
    return;
  }

  // Add the incomplete command from the last read
  std::string commands(std::move(client.incomplete_command));
  commands.append(buffer, *bytes_read);

  // Replacing '\n' with '\r'
  absl::StrReplaceAll({{"\n", "\r"}}, &commands);

  // Split into commands and dispatch
  size_t pos = 0, r_pos = 0;  // '\r' or '\n'
  while (r_pos != std::string::npos) {
    if (modem_.IsWaitingSmsPdu()) {
      r_pos = commands.find('\032', pos);  // In sms, find ctrl-z
    } else {
      r_pos = commands.find('\r', pos);
    }
    if (r_pos != std::string::npos) {
      auto command = commands.substr(pos, r_pos - pos);
      if (!command.empty()) {  // "\r\r" ?
        VLOG(1) << "AT> " << command;
        modem_.DispatchCommand(client, command);
      }
      pos = r_pos + 1;                     // Skip '\r'
    } else if (pos < commands.length()) {  // Incomplete command
      client.incomplete_command = commands.substr(pos);
      VLOG(1) << "incomplete command: " << client.incomplete_command;
    }
  }
}

void ChannelMonitor::SendUnsolicitedCommand(std::string& response) {
  // The first accepted client default to be unsolicited command channel?
  auto iter = clients_.begin();
  if (iter != clients_.end()) {
    iter->get()->SendCommandResponse(response);
  } else {
    VLOG(0) << "No client connected yet.";
  }
}

void ChannelMonitor::SendRemoteCommand(ClientId client, std::string& response) {
  auto iter = remote_clients_.begin();
  for (; iter != remote_clients_.end(); ++iter) {
    if (iter->get()->Id() == client) {
      iter->get()->SendCommandResponse(response);
      return;
    }
  }
  VLOG(0) << "Remote client has closed.";
}

void ChannelMonitor::CloseRemoteConnection(ClientId client) {
  auto iter = remote_clients_.begin();
  for (; iter != remote_clients_.end(); ++iter) {
    if (iter->get()->Id() == client) {
      iter->get()->client_read_fd_->Close();
      iter->get()->client_write_fd_->Close();
      iter->get()->is_valid = false;

      // Trigger monitor loop
      if (write_pipe_->IsOpen()) {
        // TODO(schuffelen): Handle unused result
        Result<uint64_t> unused = write_pipe_->Write("OK", sizeof("OK"));
        VLOG(0) << "asking to remove clients";
      } else {
        LOG(ERROR) << "Pipe created fail, can't trigger monitor loop";
      }
      return;
    }
  }
  VLOG(0) << "Remote client has been erased.";
}

ChannelMonitor::~ChannelMonitor() {
  if (write_pipe_->IsOpen()) {
    // TODO(schuffelen): Handle unused result
    Result<uint64_t> unused = write_pipe_->Write("KO", sizeof("KO"));
  }

  if (monitor_thread_.joinable()) {
    VLOG(0) << "waiting for monitor thread to join";
    monitor_thread_.join();
  }
}

void ChannelMonitor::removeInvalidClients(
    std::vector<std::unique_ptr<Client>>& clients) {
  auto iter = clients.begin();
  for (; iter != clients.end();) {
    if (iter->get()->is_valid) {
      ++iter;
    } else {
      VLOG(0) << "removed 1 client";
      iter = clients.erase(iter);
    }
  }
}

void ChannelMonitor::MonitorLoop() {
  do {
    cuttlefish::SharedFDSet read_set;
    read_set.Set(server_);
    read_set.Set(read_pipe_);
    for (auto& client : clients_) {
      if (client->is_valid) {
        read_set.Set(client->client_read_fd_);
      }
    }
    for (auto& client : remote_clients_) {
      if (client->is_valid) {
        read_set.Set(client->client_read_fd_);
      }
    }
    int num_fds = cuttlefish::Select(&read_set, nullptr, nullptr, nullptr);
    if (num_fds < 0) {
      LOG(ERROR) << "Select call returned error : " << strerror(errno);
      // std::exit(kSelectError);
      break;
    } else if (num_fds > 0) {
      if (read_set.IsSet(server_)) {
        AcceptIncomingConnection();
      }
      if (read_set.IsSet(read_pipe_)) {
        std::string buf(2, ' ');
        Result<uint64_t> unused =
            read_pipe_->Read(buf.data(), buf.size());  // Empty pipe
        if (buf == std::string("KO")) {
          VLOG(0) << "requested to exit now";
          break;
        }
        // clean the lists
        removeInvalidClients(clients_);
        removeInvalidClients(remote_clients_);
      }
      for (auto& client : clients_) {
        if (read_set.IsSet(client->client_read_fd_)) {
          ReadCommand(*client);
        }
      }
      removeInvalidClients(clients_);
      for (auto& client : remote_clients_) {
        if (read_set.IsSet(client->client_read_fd_)) {
          ReadCommand(*client);
        }
      }
      removeInvalidClients(remote_clients_);
    } else {
      // Ignore errors here
      LOG(ERROR) << "Select call returned error : " << strerror(errno);
    }
  } while (true);
}

}  // namespace cuttlefish
