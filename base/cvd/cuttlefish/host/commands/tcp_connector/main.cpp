/*
 * Copyright (C) 2021 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_buf.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/config/logging.h"
#include "cuttlefish/result/result.h"

DEFINE_int32(fifo_in, -1, "A pipe for incoming communication");
DEFINE_int32(fifo_out, -1, "A pipe for outgoing communication");
DEFINE_int32(data_port, -1, "TCP port to connect to");
DEFINE_string(data_path, "", "Unix server socket path to connect to");
DEFINE_int32(buffer_size, -1, "The buffer size");
DEFINE_int32(dump_packet_size, -1,
             "Dump incoming/outgoing packets up to given size");

namespace cuttlefish {
namespace {

SharedFD OpenSocket(int port) {
  static std::mutex mutex;
  std::unique_lock<std::mutex> lock(mutex);
  for (;;) {
    Result<Fd, int> fd = Fd::SocketLocalClient(port, SOCK_STREAM);
    if (fd.has_value()) {
      return std::move(*fd);
    }
    LOG(ERROR) << "Failed to open socket: " << fd.error();
    // Wait a little and try again
    lock.unlock();
    sleep(1);
    lock.lock();
  }
}

SharedFD OpenSocket(const std::string& path) {
  static std::mutex mutex;
  std::unique_lock<std::mutex> lock(mutex);
  for (;;) {
    SharedFD fd = SharedFD::SocketLocalClient(path, false, SOCK_STREAM);
    if (fd->IsOpen()) {
      return fd;
    }
    LOG(ERROR) << "Failed to open socket: " << fd->StrError();
    // Wait a little and try again
    lock.unlock();
    sleep(1);
    lock.lock();
  }
}

void DumpPackets(const char* prefix, char* buf, int size) {
  if (FLAGS_dump_packet_size < 0 || size <= 0) {
    return;
  }
  char bytes_string[1001] = {0};
  int len = FLAGS_dump_packet_size < size ? FLAGS_dump_packet_size : size;
  for (int i = 0; i < len; i++) {
    if ((i + 1) * 5 > sizeof(bytes_string)) {
      // Buffer out of bounds
      break;
    }
    sprintf(bytes_string + (i * 5), "0x%02x ", buf[i]);
  }
  if (len < size) {
    VLOG(0) << prefix << ": sz=" << size << ", first " << len << " bytes=["
            << bytes_string << "...]";
  } else {
    VLOG(0) << prefix << ": sz=" << size << ", bytes=[" << bytes_string << "]";
  }
}

int TcpConnectorMain(int argc, char** argv) {
  DefaultSubprocessLogging(argv);
  gflags::ParseCommandLineFlags(&argc, &argv, true);
  auto fifo_in = SharedFD::Dup(FLAGS_fifo_in);
  if (!fifo_in->IsOpen()) {
    LOG(ERROR) << "Error dupping fd " << FLAGS_fifo_in << ": "
               << fifo_in->StrError();
    return 1;
  }
  close(FLAGS_fifo_in);

  auto fifo_out = SharedFD::Dup(FLAGS_fifo_out);
  if (!fifo_out->IsOpen()) {
    LOG(ERROR) << "Error dupping fd " << FLAGS_fifo_out << ": "
               << fifo_out->StrError();
    return 1;
  }
  close(FLAGS_fifo_out);
  SharedFD sock;

  if (FLAGS_data_port >= 0) {
    sock = OpenSocket(FLAGS_data_port);
  } else if (!FLAGS_data_path.empty()) {
    sock = OpenSocket(FLAGS_data_path);
  } else {
    LOG(FATAL) << "Need `--data_port` or `--data_path`";
  }

  auto guest_to_host = std::thread([&]() {
    while (true) {
      std::vector<char> buf(FLAGS_buffer_size, 0);
      Result<uint64_t> data_read = fifo_in->Read(buf.data(), buf.size());
      if (!data_read.has_value()) {
        LOG(WARNING) << "Error reading from guest: " << fifo_in->StrError();
        sleep(1);
        continue;
      }
      DumpPackets("Read from FIFO", buf.data(), *data_read);
      while (WriteAll(sock, buf.data(), *data_read) == -1) {
        LOG(WARNING) << "Failed to write to host socket (will retry): "
                     << sock->StrError();
        // Wait for the host process to be ready
        sleep(1);
        sock = OpenSocket(FLAGS_data_port);
      }
    }
  });

  auto host_to_guest = std::thread([&]() {
    while (true) {
      std::vector<char> buf(FLAGS_buffer_size, 0);
      Result<uint64_t> data_read = sock->Read(buf.data(), buf.size());
      DumpPackets("Read from socket", buf.data(), data_read.value_or(0));
      if (!data_read.has_value()) {
        LOG(WARNING) << "Failed to read from host socket (will retry): "
                     << sock->StrError();
        // Wait for the host process to be ready
        sleep(1);
        sock = OpenSocket(FLAGS_data_port);
        continue;
      }
      auto wrote = WriteAll(fifo_out, buf.data(), *data_read);
      if (wrote < 0) {
        LOG(WARNING) << "Failed to write to guest: " << fifo_out->StrError();
        sleep(1);
        continue;
      }
    }
  });
  guest_to_host.join();
  host_to_guest.join();

  return 0;
}

}  // namespace
}  // namespace cuttlefish

int main(int argc, char** argv) {
  return cuttlefish::TcpConnectorMain(argc, argv);
}
