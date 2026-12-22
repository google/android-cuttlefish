//
// Copyright (C) 2019 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/streamer.h"

#include <sys/socket.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/commands/run_cvd/launch/enable_multitouch.h"
#include "cuttlefish/host/commands/run_cvd/launch/input_paths_provider.h"
#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"
#include "cuttlefish/host/commands/run_cvd/launch/sensors_socket_pair.h"
#include "cuttlefish/host/commands/run_cvd/launch/virtual_tuner_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/metrics/host/invoker.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// TODO(b/522400327): Consolidate port definitions in one place.
constexpr int kOperatorHttpsPort = 1443;

SharedFD CreateUnixInputServer(const std::string& path) {
  auto server =
      SharedFD::SocketLocalServer(path.c_str(), false, SOCK_STREAM, 0666);
  if (!server->IsOpen()) {
    LOG(ERROR) << "Unable to create unix input server: " << server->StrError();
    return {};
  }
  return server;
}

std::vector<Command> LaunchCustomActionServers(
    Command& webrtc_cmd,
    const std::vector<CustomActionServerConfig>& custom_actions) {
  bool first = true;
  std::vector<Command> commands;
  for (const auto& custom_action : custom_actions) {
    // Create a socket pair that will be used for communication between
    // WebRTC and the action server.
    Result<std::pair<Fd, Fd>, int> pair =
        Fd::SocketPair(AF_LOCAL, SOCK_STREAM, 0);
    if (!pair.has_value()) {
      LOG(ERROR) << "Unable to create custom action server socket pair: "
                 << pair.error();
      continue;
    }
    const SharedFD webrtc_socket = std::move(pair->first);
    const SharedFD action_server_socket = std::move(pair->second);

    // Launch the action server, providing its socket pair fd as the only
    // argument.
    const std::string binary = HostBinaryPath(custom_action.server);
    Command command(binary);
    command.AddParameter(action_server_socket);
    commands.emplace_back(std::move(command));

    // Pass the WebRTC socket pair fd to WebRTC.
    if (first) {
      first = false;
      webrtc_cmd.AddParameter("-action_servers=", custom_action.server, ":",
                              webrtc_socket);
    } else {
      webrtc_cmd.AppendToLastParameter(",", custom_action.server, ":",
                                       webrtc_socket);
    }
  }
  return commands;
}

bool StreamerSocketsEnabled(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  const bool is_accelerated = !IsGuestRenderingMode(instance.gpu_mode());
  return !(VmManagerIsQemu(config) && is_accelerated);
}

bool WebRtcEnabled(const CuttlefishConfig& config,
                   const CuttlefishConfig::InstanceSpecific& instance) {
  return StreamerSocketsEnabled(config, instance) &&
         instance.gpu_mode() != GpuMode::None &&
         (VmManagerIsCrosvm(config) || VmManagerIsQemu(config)) &&
         instance.enable_webrtc();
}

}  // namespace

StreamerSockets::StreamerSockets(InputPaths input_paths, SharedFD frames_server,
                                 SharedFD display_server,
                                 SharedFD websocket_display_server,
                                 SharedFD audio_server)
    : input_paths_(std::move(input_paths)),
      frames_server_(std::move(frames_server)),
      display_server_(std::move(display_server)),
      websocket_display_server_(std::move(websocket_display_server)),
      audio_server_(std::move(audio_server)) {}

Result<std::optional<StreamerSockets>> StreamerSockets::Create(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    InputPaths input_paths) {
  if (!StreamerSocketsEnabled(config, instance)) {
    return std::nullopt;
  }

  SharedFD frames_server = CreateUnixInputServer(instance.frames_socket_path());
  CF_EXPECT(frames_server->IsOpen(), frames_server->StrError());

  SharedFD display_server;
  if (instance.enable_display_server()) {
    display_server = SharedFD::SocketLocalServer(
        instance.DisplayServerSocketPath(), false, SOCK_SEQPACKET, 0666);
    CF_EXPECT(display_server->IsOpen(), display_server->StrError());
  }

  SharedFD websocket_display_server;
  if (instance.use_websocket()) {
    websocket_display_server = SharedFD::SocketLocalServer(
        instance.WebsocketDisplaySocketPath(), false, SOCK_STREAM, 0666);
    CF_EXPECT(websocket_display_server->IsOpen(),
              websocket_display_server->StrError());
  }

  SharedFD audio_server;
  if (instance.enable_audio()) {
    const std::string path = instance.audio_server_path();
    audio_server =
        SharedFD::SocketLocalServer(path, false, SOCK_SEQPACKET, 0666);
    CF_EXPECT(audio_server->IsOpen(), audio_server->StrError());
  }

  return StreamerSockets(std::move(input_paths), std::move(frames_server),
                         std::move(display_server),
                         std::move(websocket_display_server),
                         std::move(audio_server));
}

void StreamerSockets::AppendCommandArguments(
    const CuttlefishConfig::InstanceSpecific& instance, Command& cmd) const {
  const int touch_count =
      instance.display_configs().size() + instance.touchpad_configs().size();
  if (touch_count > 0) {
    cmd.AddParameter("--multitouch=", ShouldEnableMultitouch(instance));
    std::vector<std::string> touch_paths = input_paths_.touchscreen_paths;
    for (const std::string& touchpad_path : input_paths_.touchpad_paths) {
      touch_paths.push_back(touchpad_path);
    }
    cmd.AddParameter("-touch_server_paths=", absl::StrJoin(touch_paths, ","));
  }
  if (instance.enable_mouse()) {
    cmd.AddParameter("-mouse_server_path=", input_paths_.mouse_path);
  }
  if (instance.enable_gamepad()) {
    cmd.AddParameter("-gamepad_server_path=", input_paths_.gamepad_path);
  }
  cmd.AddParameter("-rotary_server_path=", input_paths_.rotary_device_path);
  cmd.AddParameter("-keyboard_server_path=", input_paths_.keyboard_path);
  if (!instance.enable_display_server()) {
    cmd.AddParameter("-frame_server_fd=", frames_server_);
  }
  if (instance.enable_audio()) {
    cmd.AddParameter("--audio_server_fd=", audio_server_);
    if (HasVirtualTunerStream(instance)) {
      cmd.AddParameter("--tuner_pcm_socket_path=",
                       VirtualTunerPcmSocketPath(instance));
    }
  }
  cmd.AddParameter("-switches_server_path=", input_paths_.switches_path);
}

std::vector<std::string> WebRtcDiagnostics(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  if (!WebRtcEnabled(config, instance)) {
    return {};
  }
  std::string url;
  if (GetInvoker() == Invoker::Podcvd) {
    // Container image used by podcvd always contains `cuttlefish-user` debian
    // package. URL starting with `https://localhost:1443` is required as port
    // 1443 in the container is exposed via port forwarding. When printing
    // this message by run_cvd in the container, podcvd captures the message
    // and modify URL with proper IP address and port.
    url = fmt::format("https://localhost:{}/devices/{}/files/client.html",
                      kOperatorHttpsPort, instance.webrtc_device_id());
  } else {
    url = fmt::format("https://localhost:{}", kOperatorHttpsPort);
  }
  return {fmt::format("Point your browser to {} to interact with the device.",
                      url)};
}

Result<std::vector<MonitorCommand>> WebRtcServerCommands(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const StreamerSockets& sockets, KernelLogMonitor& kernel_log_monitor,
    const CustomActionConfig& custom_action_config,
    WebRtcController& webrtc_controller,
    const SensorsSocketPair& sensors_socket_pair) {
  std::vector<MonitorCommand> commands;
  if (!WebRtcEnabled(config, instance)) {
    return commands;
  }

  const SharedFD kernel_log_events_pipe =
      CF_EXPECT(kernel_log_monitor.CreateSubscriberPipe());
  CF_EXPECT(kernel_log_events_pipe->IsOpen(),
            kernel_log_events_pipe->StrError());

  // Start a TCP proxy to make the host signaling server available on the
  // legacy port.
  Command sig_proxy(WebRtcSigServerProxyBinary());
  sig_proxy.AddParameter("-server_port=", config.sig_server_proxy_port());
  commands.emplace_back(std::move(sig_proxy), /* is_critical= */ false);

  auto stopper = [webrtc_controller = webrtc_controller]() mutable {
    (void)webrtc_controller.SendStopRecordingCommand();
    return StopperResult::kFailure;
  };

  Command webrtc(WebRtcBinary(), KillSubprocessFallback(stopper));

  webrtc.UnsetFromEnvironment("http_proxy");
  sockets.AppendCommandArguments(instance, webrtc);
  webrtc.AddParameter("--command_fd=", webrtc_controller.GetClientSocket());
  webrtc.AddParameter("-kernel_log_events_fd=", kernel_log_events_pipe);
  webrtc.AddParameter("-client_dir=",
                      DefaultHostArtifactsPath("usr/share/webrtc/assets"));

  if (instance.enable_display_server()) {
    commands.emplace_back(
        Command(HostBinaryPath("cvd_display_server"))
            .AddParameter("--frame_server_fd=", sockets.frames_server())
            .AddParameter("--display_server_fd=", sockets.display_server()));
  }
  if (instance.use_websocket()) {
    commands.emplace_back(
        Command(HostBinaryPath("cvd_websocket_streamer"))
            .AddParameter("--server_fd=", sockets.websocket_display_server()),
        /* is_critical= */ false);
  }

  // TODO get from launcher params
  const auto& actions = custom_action_config.CustomActionServers(instance.id());
  for (Command& action : LaunchCustomActionServers(webrtc, actions)) {
    commands.emplace_back(std::move(action));
  }

  webrtc.AddParameter("-sensors_fd=",
                      sensors_socket_pair.sensors_simulator_socket);

  commands.emplace_back(std::move(webrtc));
  return commands;
}

}  // namespace cuttlefish
