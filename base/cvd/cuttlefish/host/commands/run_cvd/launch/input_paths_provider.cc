//
// Copyright (C) 2024 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/input_paths_provider.h"

#include <sys/socket.h>  // IWYU pragma: keep: SOCK_STREAM

#include <regex>
#include <string>
#include <utility>
#include <vector>

#include "android-base/file.h"
#include "fmt/core.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/commands/run_cvd/launch/enable_multitouch.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/config_instance_derived.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// Holds all sockets related to a single vhost user input device process.
struct DeviceSockets {
  // Path to the events capture server socket.
  std::string capture_server_path;
  // Path to the events server socket.
  std::string events_server_path;
  // The events server fd. It's created and held at the launcher level to
  // ensure it already exists by the time the streamer attempts to connect.
  SharedFD events_server;
  // Unix socket for the server to which the VMM connects to. It's created and
  // held at the launcher level to ensure it already exists by the time the VMM
  // runs and attempts to connect.
  SharedFD vhu_server;
};

Result<DeviceSockets> NewDeviceSockets(const std::string& capture_server_path,
                                       const std::string& evt_server_path,
                                       const std::string& vhu_server_path) {
  DeviceSockets ret{
      .capture_server_path = capture_server_path,
      .events_server_path = evt_server_path,
      .events_server = CF_EXPECT(
          Fd::SocketLocalServer(evt_server_path, false, SOCK_STREAM, 0600),
          "Failed to create event server for device"),
      .vhu_server = CF_EXPECT(
          Fd::SocketLocalServer(vhu_server_path, false, SOCK_STREAM, 0600),
          "Failed to create vhost user socket for device"),
  };

  return ret;
}

Command NewVhostUserInputCommand(const DeviceSockets& device_sockets,
                                 const std::string& spec) {
  Command cmd(VhostUserInputBinary());
  cmd.AddParameter("--verbosity=DEBUG");
  cmd.AddParameter("--socket-fd=", device_sockets.vhu_server);
  cmd.AddParameter("--device-config=", spec);
  cmd.AddParameter("--server-fd=", device_sockets.events_server);
  cmd.AddParameter("--capture-server-path=",
                   device_sockets.capture_server_path);
  return cmd;
}

struct TemplateVars {
  int index;
  int width;
  int height;
  CuttlefishConfig::TouchpadConfig::Type type =
      CuttlefishConfig::TouchpadConfig::Type::kTouchpad;
};

std::string BuildTouchSpec(const std::string& spec_template,
                           TemplateVars vars) {
  std::string properties;
  switch (vars.type) {
    case CuttlefishConfig::TouchpadConfig::Type::kTouchpad:
      properties =
          "\"INPUT_PROP_POINTER\": 0,\n    \"INPUT_PROP_BUTTONPAD\": 2";
      break;
    case CuttlefishConfig::TouchpadConfig::Type::kTouchNavigation:
      properties = "";
      break;
  }
  const std::pair<std::string, std::string> replacements[] = {
      {"%INDEX%", std::to_string(vars.index)},
      {"%WIDTH%", std::to_string(vars.width)},
      {"%HEIGHT%", std::to_string(vars.height)},
      {"%PROPERTIES%", properties},
  };
  std::string spec = spec_template;
  for (const auto& [key, value] : replacements) {
    spec = std::regex_replace(spec, std::regex(key), value);
  }
  return spec;
}

}  // namespace

Result<VhostInputDevicesResult> VhostInputDevicesCommands(
    const CuttlefishConfig::InstanceSpecific& instance,
    LogTeeCreator& log_tee) {
  const DeviceSockets rotary_sockets =
      CF_EXPECT(NewDeviceSockets(RotaryCaptureServerPath(instance),
                                 RotaryEventsServerPath(instance),
                                 RotarySocketPath(instance)),
                "Failed to setup sockets for rotary device");
  DeviceSockets mouse_sockets;
  if (instance.enable_mouse()) {
    mouse_sockets = CF_EXPECT(NewDeviceSockets(MouseCaptureServerPath(instance),
                                               MouseEventsServerPath(instance),
                                               MouseSocketPath(instance)),
                              "Failed to setup sockets for mouse device");
  }
  DeviceSockets gamepad_sockets;
  if (instance.enable_gamepad()) {
    gamepad_sockets =
        CF_EXPECT(NewDeviceSockets(GamepadCaptureServerPath(instance),
                                   GamepadEventsServerPath(instance),
                                   GamepadSocketPath(instance)),
                  "Failed to setup sockets for gamepad device");
  }
  const DeviceSockets keyboard_sockets =
      CF_EXPECT(NewDeviceSockets(KeyboardCaptureServerPath(instance),
                                 KeyboardEventsServerPath(instance),
                                 KeyboardSocketPath(instance)),
                "Failed to setup sockets for keyboard device");
  const DeviceSockets switches_sockets =
      CF_EXPECT(NewDeviceSockets(SwitchesCaptureServerPath(instance),
                                 SwitchesEventsServerPath(instance),
                                 SwitchesSocketPath(instance)),
                "Failed to setup sockets for switches device");
  std::vector<DeviceSockets> touchscreen_sockets;
  touchscreen_sockets.reserve(instance.display_configs().size());
  for (int i = 0; i < instance.display_configs().size(); ++i) {
    touchscreen_sockets.emplace_back(
        CF_EXPECTF(NewDeviceSockets(instance.touch_capture_server_path(i),
                                    instance.touch_events_server_path(i),
                                    instance.touch_socket_path(i)),
                   "Failed to setup sockets for touchscreen {}", i));
  }
  std::vector<DeviceSockets> touchpad_sockets;
  touchpad_sockets.reserve(instance.touchpad_configs().size());
  for (int i = 0; i < instance.touchpad_configs().size(); ++i) {
    const int idx = touchscreen_sockets.size() + i;
    touchpad_sockets.emplace_back(
        CF_EXPECTF(NewDeviceSockets(instance.touch_capture_server_path(idx),
                                    instance.touch_events_server_path(idx),
                                    instance.touch_socket_path(idx)),
                   "Failed to setup sockets for touchpad {}", i));
  }

  VhostInputDevicesResult result;
  result.paths.rotary_device_path = rotary_sockets.events_server_path;
  result.paths.mouse_path = mouse_sockets.events_server_path;
  result.paths.gamepad_path = gamepad_sockets.events_server_path;
  result.paths.keyboard_path = keyboard_sockets.events_server_path;
  result.paths.switches_path = switches_sockets.events_server_path;
  result.paths.touchscreen_paths.reserve(touchscreen_sockets.size());
  for (const DeviceSockets& sockets : touchscreen_sockets) {
    result.paths.touchscreen_paths.emplace_back(sockets.events_server_path);
  }
  result.paths.touchpad_paths.reserve(touchpad_sockets.size());
  for (const DeviceSockets& sockets : touchpad_sockets) {
    result.paths.touchpad_paths.emplace_back(sockets.events_server_path);
  }

  Command rotary_cmd =
      NewVhostUserInputCommand(rotary_sockets, DefaultRotaryDeviceSpec());
  Command rotary_log_tee =
      CF_EXPECT(log_tee.CreateLogTee(rotary_cmd, "vhost_user_rotary",
                                     Command::StdIoChannel::kStdErr),
                "Failed to create log tee command for rotary device");
  result.commands.emplace_back(std::move(rotary_cmd));
  result.commands.emplace_back(std::move(rotary_log_tee));

  if (instance.enable_mouse()) {
    Command mouse_cmd =
        NewVhostUserInputCommand(mouse_sockets, DefaultMouseSpec());
    Command mouse_log_tee =
        CF_EXPECT(log_tee.CreateLogTee(mouse_cmd, "vhost_user_mouse",
                                       Command::StdIoChannel::kStdErr),
                  "Failed to create log tee command for mouse device");
    result.commands.emplace_back(std::move(mouse_cmd));
    result.commands.emplace_back(std::move(mouse_log_tee));
  }

  if (instance.enable_gamepad()) {
    Command gamepad_cmd =
        NewVhostUserInputCommand(gamepad_sockets, DefaultGamepadSpec());
    Command gamepad_log_tee =
        CF_EXPECT(log_tee.CreateLogTee(gamepad_cmd, "vhost_user_gamepad",
                                       Command::StdIoChannel::kStdErr),
                  "Failed to create log tee command for gamepad device");
    result.commands.emplace_back(std::move(gamepad_cmd));
    result.commands.emplace_back(std::move(gamepad_log_tee));
  }

  const std::string keyboard_spec =
      instance.custom_keyboard_config().value_or(DefaultKeyboardSpec());
  Command keyboard_cmd =
      NewVhostUserInputCommand(keyboard_sockets, keyboard_spec);
  Command keyboard_log_tee =
      CF_EXPECT(log_tee.CreateLogTee(keyboard_cmd, "vhost_user_keyboard",
                                     Command::StdIoChannel::kStdErr),
                "Failed to create log tee command for keyboard device");
  result.commands.emplace_back(std::move(keyboard_cmd));
  result.commands.emplace_back(std::move(keyboard_log_tee));

  Command switches_cmd =
      NewVhostUserInputCommand(switches_sockets, DefaultSwitchesSpec());
  Command switches_log_tee =
      CF_EXPECT(log_tee.CreateLogTee(switches_cmd, "vhost_user_switches",
                                     Command::StdIoChannel::kStdErr),
                "Failed to create log tee command for switches device");
  result.commands.emplace_back(std::move(switches_cmd));
  result.commands.emplace_back(std::move(switches_log_tee));

  const bool use_multi_touch = ShouldEnableMultitouch(instance);

  const std::string touchscreen_template_path =
      use_multi_touch ? DefaultMultiTouchscreenSpecTemplate()
                      : DefaultSingleTouchscreenSpecTemplate();
  const std::string touchscreen_template = CF_EXPECTF(
      ReadFileContents(touchscreen_template_path),
      "Failed to load touchscreen template: {}", touchscreen_template_path);
  for (int i = 0; i < instance.display_configs().size(); ++i) {
    const int width = instance.display_configs()[i].width;
    const int height = instance.display_configs()[i].height;
    const std::string spec = BuildTouchSpec(
        touchscreen_template, {.index = i, .width = width, .height = height});
    const std::string spec_path =
        instance.PerInstanceInternalPath(fmt::format("touchscreen_spec_{}", i));
    CF_EXPECTF(android::base::WriteStringToFile(spec, spec_path,
                                                true /*follow symlinks*/),
               "Failed to write touchscreen spec to file: {}", spec_path);
    Command touchscreen_cmd =
        NewVhostUserInputCommand(touchscreen_sockets[i], spec_path);
    Command touchscreen_log_tee = CF_EXPECTF(
        log_tee.CreateLogTee(touchscreen_cmd,
                             fmt::format("vhost_user_touchscreen_{}", i),
                             Command::StdIoChannel::kStdErr),
        "Failed to create log tee for touchscreen device", i);
    result.commands.emplace_back(std::move(touchscreen_cmd));
    result.commands.emplace_back(std::move(touchscreen_log_tee));
  }

  const std::string touchpad_template_path =
      use_multi_touch ? DefaultMultiTouchpadSpecTemplate()
                      : DefaultSingleTouchpadSpecTemplate();
  const std::string touchpad_template = CF_EXPECTF(
      ReadFileContents(touchpad_template_path),
      "Failed to load touchpad template: {}", touchpad_template_path);
  for (int i = 0; i < instance.touchpad_configs().size(); ++i) {
    const int width = instance.touchpad_configs()[i].width;
    const int height = instance.touchpad_configs()[i].height;
    const CuttlefishConfig::TouchpadConfig::Type type =
        instance.touchpad_configs()[i].type;
    const std::string spec = BuildTouchSpec(
        touchpad_template,
        {.index = i, .width = width, .height = height, .type = type});
    const std::string spec_path =
        instance.PerInstanceInternalPath(fmt::format("touchpad_spec_{}", i));
    CF_EXPECTF(android::base::WriteStringToFile(spec, spec_path,
                                                true /*follow symlinks*/),
               "Failed to write touchpad spec to file: {}", spec_path);
    Command touchpad_cmd =
        NewVhostUserInputCommand(touchpad_sockets[i], spec_path);
    Command touchpad_log_tee =
        CF_EXPECTF(log_tee.CreateLogTee(
                       touchpad_cmd, fmt::format("vhost_user_touchpad_{}", i),
                       Command::StdIoChannel::kStdErr),
                   "Failed to create log tee for touchpad {}", i);
    result.commands.emplace_back(std::move(touchpad_cmd));
    result.commands.emplace_back(std::move(touchpad_log_tee));
  }

  return result;
}

}  // namespace cuttlefish
