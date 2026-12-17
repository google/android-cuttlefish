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

#include "cuttlefish/host/commands/run_cvd/launch/wmediumd_server.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cuttlefish/common/libs/utils/wait_for_unix_socket.h"
#include "cuttlefish/host/commands/run_cvd/launch/grpc_socket_creator.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<void> WaitForExternalWmediumd(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance) {
  if (!environment.enable_wifi() || !config.virtio_mac80211_hwsim() ||
      instance.start_wmediumd_instance()) {
    return {};
  }
#ifdef __linux__
  if (!environment.wmediumd_api_server_socket().empty()) {
    CF_EXPECT(WaitForUnixSocket(environment.wmediumd_api_server_socket(), 30));
  }
  CF_EXPECT(WaitForUnixSocket(environment.vhost_user_mac80211_hwsim(), 30));
  return {};
#else
  return CF_ERR("Cannot start wmediumd outside of Linux.");
#endif
}

WmediumdServer::WmediumdServer(
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    GrpcSocketCreator& grpc_socket, std::string config_path)
    : environment_(environment),
      instance_(instance),
      log_tee_(log_tee),
      grpc_socket_(grpc_socket),
      config_path_(std::move(config_path)) {}

Result<std::unique_ptr<WmediumdServer>> WmediumdServer::Create(
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    GrpcSocketCreator& grpc_socket) {
  std::string config_path;
  if (instance.start_wmediumd_instance()) {
    // If wmediumd configuration is given, use it
    if (!environment.wmediumd_config().empty()) {
      config_path = environment.wmediumd_config();
    } else {
      // Otherwise, generate wmediumd configuration using the current wifi mac
      // prefix before start
      config_path = environment.PerEnvironmentPath("wmediumd.cfg");
      Command gen_config_cmd(WmediumdGenConfigBinary());
      gen_config_cmd.AddParameter("-o", config_path);
      gen_config_cmd.AddParameter("-p", environment.wmediumd_mac_prefix());

      const int success = gen_config_cmd.Start().Wait();
      CF_EXPECT(success == 0, "Unable to run " << gen_config_cmd.Executable()
                                               << ". Exited with status "
                                               << success);
    }
  }
  return std::unique_ptr<WmediumdServer>(new WmediumdServer(
      environment, instance, log_tee, grpc_socket, std::move(config_path)));
}

Result<std::vector<MonitorCommand>> WmediumdServer::Commands() {
  if (!Enabled()) {
    return {};
  }
  Command cmd(WmediumdBinary());
  cmd.AddParameter("-u", environment_.vhost_user_mac80211_hwsim());
  cmd.AddParameter("-a", environment_.wmediumd_api_server_socket());
  cmd.AddParameter("-c", config_path_);

  cmd.AddParameter("--grpc_uds_path=", grpc_socket_.CreateGrpcSocket(Name()));

  std::vector<MonitorCommand> commands;
  commands.emplace_back(CF_EXPECT(log_tee_.CreateFullLogTee(cmd, "wmediumd")));
  commands.emplace_back(std::move(cmd));
  return commands;
}

std::string WmediumdServer::Name() const { return "WmediumdServer"; }

bool WmediumdServer::Enabled() const {
  return instance_.start_wmediumd_instance();
}

Result<void> WmediumdServer::WaitForAvailability() {
  if (Enabled()) {
#ifdef __linux__
    if (!environment_.wmediumd_api_server_socket().empty()) {
      CF_EXPECT(
          WaitForUnixSocket(environment_.wmediumd_api_server_socket(), 30));
    }
    CF_EXPECT(WaitForUnixSocket(environment_.vhost_user_mac80211_hwsim(), 30));
#else
    return CF_ERR("Cannot start wmediumd outside of Linux.");
#endif
  }

  return {};
}

std::unordered_set<SetupFeature*> WmediumdServer::Dependencies() const {
  return {};
}

Result<void> WmediumdServer::ResultSetup() { return {}; }

}  // namespace cuttlefish
