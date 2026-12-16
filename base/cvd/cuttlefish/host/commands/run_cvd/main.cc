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
#include <memory>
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
#include "cuttlefish/host/libs/vm_manager/vm_manager.h"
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

    std::vector<MonitorCommand> all_commands;
    all_commands.emplace_back(std::move(kernel_log_monitor_).BuildCommand());
    for (MonitorCommand& command : commands) {
      all_commands.push_back(std::move(command));
    }

    {
      CF_TRACE("RunServerLoop");
      CF_EXPECT(server_loop_.Run(std::move(all_commands)));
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
    const CuttlefishConfig::InstanceSpecific* instance,
    const SnapshotControlFiles* snapshot_control_files,
    const SharedFD* fg_launcher_pipe, KernelLogMonitor* kernel_log_monitor,
    WebRtcController* webrtc_controller,
    const vm_manager::VmManager* vm_manager) {
  return fruit::createComponent()
      .addMultibinding<InstanceLifecycle, InstanceLifecycle>()
      .addMultibinding<LateInjected, InstanceLifecycle>()
      .bindInstance(*config)
      .bindInstance(*instance)
      .bindInstance(*snapshot_control_files)
      .bindInstance(*fg_launcher_pipe)
      .bindInstance(*kernel_log_monitor)
      .bindInstance(*webrtc_controller)
      .bindInstance(*vm_manager)
      .install(bootStateMachineComponent)
      .install(serverLoopComponent);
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
  // Kept alive for the lifetime of ServerLoop::Run() because VMM prerequisite
  // callbacks reference both this vector and the dependency objects it points
  // to.
  std::vector<vm_manager::VmmDependencyCommand*> vmm_deps;
  const auto create_kernel_log_pipe = [&kernel_log_monitor]() {
    return kernel_log_monitor.CreateSubscriberPipe();
  };
#ifdef __linux__
  AppendCommands(commands, AutomotiveProxyService(*config));
  AppendCommands(commands, CF_EXPECT(ModemSimulator(instance)));
  AppendCommands(commands, CF_EXPECT(TombstoneReceiver(instance)));
  std::unique_ptr<Mcu> mcu = CF_EXPECT(Mcu::Create(instance, log_tee));
  vmm_deps.push_back(mcu.get());
  VhostDeviceRtc vhost_device_rtc(log_tee, instance);
  vmm_deps.push_back(&vhost_device_rtc);
  VhostDeviceVsock vhost_device_vsock(log_tee, instance, *config);
  vmm_deps.push_back(&vhost_device_vsock);
  VhostInputDevicesResult vhost_input_devices =
      CF_EXPECT(VhostInputDevicesCommands(instance, log_tee));
  AppendCommands(commands, std::move(vhost_input_devices.commands));
  CF_EXPECT(ValidateWmediumdService(*config, environment, instance));
  std::unique_ptr<WmediumdServer> wmediumd_server = CF_EXPECT(
      WmediumdServer::Create(environment, instance, log_tee, grpc_socket));
  vmm_deps.push_back(wmediumd_server.get());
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
  std::unique_ptr<vm_manager::VmmDependencyCommand> ti50_emulator =
      CF_EXPECT(CreateTi50Emulator(instance, log_tee));
  vmm_deps.push_back(ti50_emulator.get());
  AppendCommands(commands,
                 CF_EXPECT(VhostUserMediaDevicesCommands(instance, log_tee)));
#endif
  std::unique_ptr<Cvdalloc> cvdalloc = CF_EXPECT(Cvdalloc::Create(instance));
  vmm_deps.push_back(cvdalloc.get());
  for (vm_manager::VmmDependencyCommand* dep : vmm_deps) {
    if (dep->Enabled()) {
      AppendCommands(commands, CF_EXPECT(dep->Commands()));
    }
  }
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

  // VMM processes must be appended after all vhost-user and dependency
  // processes so they are stopped before their backends on shutdown.
#ifdef __linux__
  AppendCommands(commands, CF_EXPECT(OpenWrtCommands(
                               *config, environment, instance, log_tee,
                               *wmediumd_server, *cvdalloc)));
#endif
  const std::unique_ptr<vm_manager::VmManager> vmm =
      vm_manager::GetVmManager(config->vm_manager(), instance.target_arch());
  CF_EXPECTF(vmm && vmm->IsSupported(),
             "Invalid or unsupported VMM/Arch: \"{}\" \"{}\"",
             config->vm_manager(), static_cast<int>(instance.target_arch()));
  AppendCommands(commands,
                 CF_EXPECT(vmm->StartCommands(*config, adb_config, vmm_deps)));

  fruit::Injector<> injector(
      runCvdComponent, config, &instance, &snapshot_control_files,
      &fg_launcher_pipe, &kernel_log_monitor, &webrtc_controller, vmm.get());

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
