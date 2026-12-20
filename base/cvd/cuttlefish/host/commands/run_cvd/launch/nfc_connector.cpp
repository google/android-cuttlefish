//
// Copyright 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/run_cvd/launch/nfc_connector.h"

#include <stddef.h>

#include <optional>
#include <string>
#include <vector>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/files/create_or_reuse_and_drain_fifo.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/process_monitor/monitor_command.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

constexpr const size_t kBufferSize = 1024;

namespace cuttlefish {

Result<std::optional<MonitorCommand>> NfcConnector(
    const CuttlefishConfig& config,
    const CuttlefishConfig::EnvironmentSpecific& environment,
    const CuttlefishConfig::InstanceSpecific& instance) {
  if (!config.enable_host_nfc_connector()) {
    return {};
  }
  std::vector<std::string> fifo_paths = {
      instance.PerInstanceInternalPath("nfc_fifo_vm.in"),
      instance.PerInstanceInternalPath("nfc_fifo_vm.out"),
  };
  std::vector<SharedFD> fifos;
  for (const auto& path : fifo_paths) {
    fifos.emplace_back(CF_EXPECT(CreateOrReuseAndDrainFifo(path, 0660)));
  }
  return Command(TcpConnectorBinary())
      .AddParameter("-fifo_out=", fifos[0])
      .AddParameter("-fifo_in=", fifos[1])
      .AddParameter("-data_path=", environment.casimir_nci_socket_path())
      .AddParameter("-buffer_size=", kBufferSize);
}

}  // namespace cuttlefish
