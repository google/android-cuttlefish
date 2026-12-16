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

#pragma once

#include <optional>
#include <string>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/frontend/webrtc/webrtc_command_channel.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class WebRtcController {
 public:
  static Result<WebRtcController> Create();

  SharedFD GetClientSocket() const;
  Result<void> SendStartRecordingCommand();
  Result<void> SendStopRecordingCommand();
  Result<void> SendScreenshotDisplayCommand(int display_number,
                                            const std::string& screenshot_path);

 private:
  WebRtcController(SharedFD client_socket, SharedFD host_socket);

  SharedFD client_socket_;
  std::optional<WebrtcClientCommandChannel> command_channel_;
};

}  // namespace cuttlefish
