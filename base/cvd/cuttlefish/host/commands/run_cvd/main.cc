/*
 * Copyright (C) 2017 The Android Open Source Project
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

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "fruit/component.h"
#include "fruit/injector.h"
#include "fruit/macro.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/host/commands/run_cvd/boot_state_machine.h"
#include "cuttlefish/host/commands/run_cvd/launch/automotive_proxy.h"
#include "cuttlefish/host/commands/run_cvd/launch/bluetooth_connector.h"
#include "cuttlefish/host/commands/run_cvd/launch/car_audiocontrol_proxy.h"
#include "cuttlefish/host/commands/run_cvd/launch/casimir.h"
#include "cuttlefish/host/commands/run_cvd/launch/casimir_control_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/console_forwarder.h"
#include "cuttlefish/host/commands/run_cvd/launch/control_env_proxy_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/cvdalloc.h"
#include "cuttlefish/host/commands/run_cvd/launch/echo_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/gnss_grpc_proxy.h"
#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/input_paths_provider.h"
#include "cuttlefish/host/commands/run_cvd/launch/kernel_log_monitor.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/logcat_receiver.h"
#include "cuttlefish/host/commands/run_cvd/launch/mcu.h"
#include "cuttlefish/host/commands/run_cvd/launch/modem.h"
#include "cuttlefish/host/commands/run_cvd/launch/netsim_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/nfc_connector.h"
#include "cuttlefish/host/commands/run_cvd/launch/open_wrt.h"
#include "cuttlefish/host/commands/run_cvd/launch/openwrt_control_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/pica.h"
#include "cuttlefish/host/commands/run_cvd/launch/root_canal.h"
#include "cuttlefish/host/commands/run_cvd/launch/screen_recording_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/secure_env.h"
#include "cuttlefish/host/commands/run_cvd/launch/sensors_simulator.h"
#include "cuttlefish/host/commands/run_cvd/launch/sensors_socket_pair.h"
#include "cuttlefish/host/commands/run_cvd/launch/snapshot_control_files.h"
#include "cuttlefish/host/commands/run_cvd/launch/streamer.h"
#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator.h"
#include "cuttlefish/host/commands/run_cvd/launch/tombstone_receiver.h"
#include "cuttlefish/host/commands/run_cvd/launch/uwb_connector.h"
#include "cuttlefish/host/commands/run_cvd/launch/vhal_proxy_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/vhost_device_rtc.h"
#include "cuttlefish/host/commands/run_cvd/launch/vhost_device_vsock.h"
#include "cuttlefish/host/commands/run_cvd/launch/vhost_user_media_devices.h"
#include "cuttlefish/host/commands/run_cvd/launch/virtual_tuner_server.h"
#include "cuttlefish/host/commands/run_cvd/launch/webrtc_controller.h"
#include "cuttlefish/host/commands/run_cvd/launch/wmediumd_server.h"
#include "cuttlefish/host/commands/run_cvd/reporting.h"
#include "cuttlefish/host/commands/run_cvd/server_loop.h"
#include "cuttlefish/host/commands/run_cvd/validate.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/adb/adb_config_fragment.h"
#include "cuttlefish/host/libs/config/adb/launch.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config_fragment.h"
#include "cuttlefish/host/libs/config/fastboot/launch.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/host/libs/feature/inject.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/host/libs/version/version.h"
#include "cuttlefish/host/libs/vm_manager/create_vm_manager.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class InstanceLifecycle : public LateInjected {
 public:
  INJECT(InstanceLifecycle(ServerLoop& server_loop,
                           KernelLogMonitor& kernel_log_monitor))
      : server_loop_(server_loop), kernel_log_monitor_(kernel_log_monitor) {}

  Result<void> LateInject(fruit::Injector<>& injector) override {
    setup_features_ = injector.getMultibindings<SetupFeature>();
    return {};
  }

  Result<void> Run(std::vector<MonitorCommand> commands) {
    {
      CF_TRACE("RunFeatureSetup");
      CF_EXPECT(SetupFeature::RunSetup(setup_features_));
    }

    commands.emplace_back(std::move(kernel_log_monitor_).BuildCommand());

    {
      CF_TRACE("RunServerLoop");
      CF_EXPECT(server_loop_.Run(std::move(commands)));
    }

    return {};
  }

 private:
  ServerLoop& server_loop_;
  KernelLogMonitor& kernel_log_monitor_;
  std::vector<SetupFeature*> setup_features_;
};

fruit::Component<> runCvdComponent(
    const CuttlefishConfig* config,
    const CuttlefishConfig::EnvironmentSpecific* environment,
    const CuttlefishConfig::InstanceSpecific* instance, LogTeeCreator* log_tee,
    GrpcSocketCreator* grpc_socket,
    const SnapshotControlFiles* snapshot_control_files,
    const AdbConfig* adb_config, const SharedFD* fg_launcher_pipe,
    KernelLogMonitor* kernel_log_monitor, WebRtcController* webrtc_controller) {
  // WARNING: The install order indirectly controls the order that processes
  // are started and stopped. The start order shouldn't matter, but if the stop
  // order is inccorect, then some processes may crash on shutdown. For
  // example, vhost-user processes must be stopped *after* VMM processes (so,
  // sort vhost-user before VMM in this list).
  return fruit::createComponent()
      .addMultibinding<InstanceLifecycle, InstanceLifecycle>()
      .addMultibinding<LateInjected, InstanceLifecycle>()
      .bindInstance(*config)
      .bindInstance(*instance)
      .bindInstance(*environment)
      .bindInstance(*log_tee)
      .bindInstance(*grpc_socket)
      .bindInstance(*snapshot_control_files)
      .bindInstance(*adb_config)
      .bindInstance(*fg_launcher_pipe)
      .bindInstance(*kernel_log_monitor)
      .bindInstance(*webrtc_controller)
#ifdef __linux__
      .install(McuComponent)
      .install(VhostDeviceRtcComponent)
      .install(VhostDeviceVsockComponent)
      .install(WmediumdServerComponent)
      .install(Ti50EmulatorComponent, instance)
#endif
      .install(CvdallocComponent)
      .install(bootStateMachineComponent)
      .install(serverLoopComponent)
#ifdef __linux__
      // OpenWrtComponent spawns a VMM and so has similar install order
      // requirements to VmManagerComponent.
      .install(OpenWrtComponent)
#endif
      .install(vm_manager::VmManagerComponent);
}

void AppendCommands(std::vector<MonitorCommand>& dest, MonitorCommand command) {
  dest.push_back(std::move(command));
}

void AppendCommands(std::vector<MonitorCommand>& dest,
                    std::optional<MonitorCommand> command) {
  if (command.has_value()) {
    dest.push_back(std::move(*command));
  }
}

void AppendCommands(std::vector<MonitorCommand>& dest,
                    std::vector<MonitorCommand> commands) {
  for (MonitorCommand& command : commands) {
    dest.push_back(std::move(command));
  }
}

Result<void> StdinValid() {
  CF_EXPECT(!isatty(0),
            "stdin was a tty, expected to be passed the output of a"
            " previous stage. Did you mean to run launch_cvd?");
  CF_EXPECT(errno != EBADF,
            "stdin was not a valid file descriptor, expected to be passed the "
            "output of assemble_cvd. Did you mean to run launch_cvd?");
  return {};
}

void ConfigureLogs(const CuttlefishConfig& config,
                   const CuttlefishConfig::InstanceSpecific& instance) {
  auto log_path = instance.launcher_log_path();

  if (!FileHasContent(log_path)) {
    std::ofstream launcher_log_ofstream(log_path.c_str());
    auto assembly_path = config.AssemblyPath(kLogNameAssembleCvd);
    std::ifstream assembly_log_ifstream(assembly_path);
    if (assembly_log_ifstream) {
      auto assemble_log = ReadFile(assembly_path);
      launcher_log_ofstream << assemble_log;
    }
  }
  std::string prefix;
  if (config.Instances().size() > 1) {
    prefix = instance.instance_name() + ": ";
  }
  LogToStderrAndFiles({log_path}, prefix);
}

}  // namespace

Result<void> RunCvdMain(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  google::ParseCommandLineFlags(&argc, &argv, false);

  CF_EXPECT(StdinValid(), "Invalid stdin");
  auto config = CF_EXPECT(CuttlefishConfig::Get());
  auto environment = config->ForDefaultEnvironment();
  auto instance = config->ForDefaultInstance();
  ConfigureLogs(*config, instance);

  AdbConfig adb_config;
  AdbConfigFragment adb_fragment(adb_config);
  CF_EXPECT(config->LoadFragment(adb_fragment));

  FastbootConfig fastboot_config;
  FastbootConfigFragment fastboot_fragment(fastboot_config);
  CF_EXPECT(config->LoadFragment(fastboot_fragment));

  CustomActionConfig custom_action_config;
  CF_EXPECT(config->LoadFragment(custom_action_config));

  // ProcessLeader can redirect output when daemonizing, so print diagnostics
  // early.
  std::vector<std::string> diagnostics = {
      // TODO(rammuthiah) replace this with a more thorough cvd host package
      // version scheme. Currently this only reports the Build Number of
      // run_cvd and it is possible for other host binaries to be from
      // different versions.
      "Launcher Build ID: " + GetVcsId(),
      ConsoleInfo(instance),
  };
#ifdef __linux__
  for (std::string& line : WebRtcDiagnostics(*config, instance)) {
    diagnostics.push_back(std::move(line));
  }
#endif
  PrintDiagnostics(diagnostics);

  // Run host validations before ProcessLeader daemonizes (and redirects
  // output) and before VMMs open the TAP devices.
  CF_EXPECT(ValidateTapDevices(instance));
  CF_EXPECT(ValidateHostConfiguration());
  CF_EXPECT(ValidateHostKernel());

  const SharedFD fg_launcher_pipe = CF_EXPECT(ProcessLeader(*config, instance));

  LogTeeCreator log_tee(instance);
  GrpcSocketCreator grpc_socket(instance);
  const SnapshotControlFiles snapshot_control_files =
      CF_EXPECT(SnapshotControlFiles::Create(instance));
  const SensorsSocketPair sensors_socket_pair =
      CF_EXPECT(SensorsSocketPair::Create());
  KernelLogMonitor kernel_log_monitor =
      CF_EXPECT(KernelLogMonitor::Create(instance));
  WebRtcController webrtc_controller = CF_EXPECT(WebRtcController::Create());

  std::vector<MonitorCommand> commands;
  const auto create_kernel_log_pipe = [&kernel_log_monitor]() {
    return kernel_log_monitor.CreateSubscriberPipe();
  };
#ifdef __linux__
  AppendCommands(commands, AutomotiveProxyService(*config));
  AppendCommands(commands, CF_EXPECT(ModemSimulator(instance)));
  AppendCommands(commands, CF_EXPECT(TombstoneReceiver(instance)));
  VhostInputDevicesResult vhost_input_devices =
      CF_EXPECT(VhostInputDevicesCommands(instance, log_tee));
  AppendCommands(commands, std::move(vhost_input_devices.commands));
  const std::optional<StreamerSockets> streamer_sockets =
      CF_EXPECT(StreamerSockets::Create(*config, instance,
                                        std::move(vhost_input_devices.paths)));
  if (streamer_sockets.has_value()) {
    AppendCommands(commands, CF_EXPECT(WebRtcServerCommands(
                                 *config, instance, *streamer_sockets,
                                 kernel_log_monitor, custom_action_config,
                                 webrtc_controller, sensors_socket_pair)));
  }
  AppendCommands(commands, VhalProxyServer(instance));
  AppendCommands(commands,
                 CF_EXPECT(CarAudioControlProxy(instance, grpc_socket)));
  AppendCommands(commands,
                 CF_EXPECT(VirtualTunerServer(instance, grpc_socket)));
  AppendCommands(commands,
                 CF_EXPECT(VhostUserMediaDevicesCommands(instance, log_tee)));
#endif
  AppendCommands(commands, CF_EXPECT(CasimirControlServer(
                               *config, environment, instance, grpc_socket)));
  AppendCommands(commands, CF_EXPECT(ScreenRecordingServer(grpc_socket)));
  AppendCommands(commands, CF_EXPECT(AdbCommands(*config, instance, adb_config,
                                                 create_kernel_log_pipe)));
  AppendCommands(commands, CF_EXPECT(FastbootCommands(instance, fastboot_config,
                                                      create_kernel_log_pipe)));
  AppendCommands(commands, CF_EXPECT(BluetoothConnector(*config, instance)));
  AppendCommands(commands,
                 CF_EXPECT(NfcConnector(*config, environment, instance)));
  AppendCommands(commands, CF_EXPECT(UwbConnector(*config, instance)));
  AppendCommands(commands, CF_EXPECT(ConsoleForwarder(instance)));
  AppendCommands(commands, ControlEnvProxyServerCommand(instance, grpc_socket));
  AppendCommands(commands, EchoServer(grpc_socket));
  AppendCommands(commands,
                 CF_EXPECT(GnssGrpcProxyServer(instance, grpc_socket)));
  AppendCommands(commands, CF_EXPECT(LogcatReceiver(instance)));
  AppendCommands(
      commands, OpenwrtControlServerCommand(*config, environment, grpc_socket));
  AppendCommands(commands, CF_EXPECT(Pica(*config, instance, log_tee)));
  AppendCommands(commands,
                 CF_EXPECT(RootCanalCommands(*config, instance, log_tee)));
  AppendCommands(commands,
                 CF_EXPECT(Casimir(*config, environment, instance, log_tee)));
  AppendCommands(commands, CF_EXPECT(NetsimServerCommands(*config, instance,
                                                          grpc_socket)));
  AppendCommands(commands,
                 CF_EXPECT(SecureEnv(*config, instance, snapshot_control_files,
                                     kernel_log_monitor)));
  AppendCommands(commands,
                 CF_EXPECT(SensorsSimulator(instance, sensors_socket_pair,
                                            kernel_log_monitor)));

  fruit::Injector<> injector(runCvdComponent, config, &environment, &instance,
                             &log_tee, &grpc_socket, &snapshot_control_files,
                             &adb_config, &fg_launcher_pipe,
                             &kernel_log_monitor, &webrtc_controller);

  for (auto& late_injected : injector.getMultibindings<LateInjected>()) {
    CF_EXPECT(late_injected->LateInject(injector));
  }

  auto instance_bindings = injector.getMultibindings<InstanceLifecycle>();
  CF_EXPECT(instance_bindings.size() == 1);
  CF_EXPECT(
      instance_bindings[0]->Run(std::move(commands)));  // Should not return

  return CF_ERR("The server loop returned, it should never happen!!");
}

}  // namespace cuttlefish

int main(int argc, char** argv) {
  auto result = cuttlefish::RunCvdMain(argc, argv);
  if (result.has_value()) {
    return 0;
  }
  LOG(ERROR) << result.error();
  abort();
}
