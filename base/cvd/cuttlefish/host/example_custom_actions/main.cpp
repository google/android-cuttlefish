/*
 * Copyright (C) 2020 The Android Open Source Project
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
#include <stddef.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_buf.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/config/config_utils.h"

// Messages are always 128 bytes.
static constexpr size_t kMessageSize = 128;

int main(int argc, char** argv) {
  if (argc <= 1) {
    return 1;
  }

  // Connect to WebRTC
  int fd = std::atoi(argv[1]);
  LOG(INFO) << "Connecting to WebRTC server...";
  cuttlefish::SharedFD webrtc_socket =
      cuttlefish::Fd::Dup(fd).value_or(cuttlefish::Fd());
  close(fd);
  if (webrtc_socket->IsOpen()) {
    LOG(INFO) << "Connected";
  } else {
    LOG(ERROR) << "Could not connect, exiting...";
    return 1;
  }

  // Track state for our two commands.
  bool statusbar_expanded = false;
  bool dnd_on = false;

  char buf[kMessageSize];
  while (1) {
    // Read the command message from the socket.
    if (!webrtc_socket->IsOpen()) {
      LOG(WARNING) << "WebRTC was closed.";
      break;
    }
    if (cuttlefish::ReadExact(webrtc_socket, buf, kMessageSize) !=
        kMessageSize) {
      LOG(WARNING) << "Failed to read the correct number of bytes.";
      break;
    }
    std::vector<absl::string_view> split = absl::StrSplit(buf, ':');
    CHECK(split.size() == 2) << "Malformed message: " << buf;
    absl::string_view command = split[0];
    absl::string_view state = split[1];

    // Ignore button-release events, when state != down.
    if (state != "down") {
      continue;
    }

    // Demonstrate two commands. For demonstration purposes these two
    // commands use adb shell, but commands can execute any action you choose.
    std::string adb_shell_command = cuttlefish::HostBinaryPath("adb");
    if (command == "settings") {
      adb_shell_command += " shell cmd statusbar ";
      adb_shell_command += statusbar_expanded ? "collapse" : "expand-settings";
      statusbar_expanded = !statusbar_expanded;
    } else if (command == "alert") {
      adb_shell_command += " shell cmd notification set_dnd ";
      adb_shell_command += dnd_on ? "off" : "on";
      dnd_on = !dnd_on;
    } else {
      LOG(WARNING) << "Unexpected command: " << buf;
    }

    if (!adb_shell_command.empty()) {
      if (system(adb_shell_command.c_str()) != 0) {
        LOG(ERROR) << "Failed to run command: " << adb_shell_command;
      }
    }
  }
}
