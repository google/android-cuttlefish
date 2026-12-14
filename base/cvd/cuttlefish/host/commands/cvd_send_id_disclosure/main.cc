/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include <string>

#include "absl/log/log.h"
#include "fmt/format.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/host/commands/cvd_send_id_disclosure/cellular_identifier_disclosure_command_builder.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/io/writer.h"
#include "cuttlefish/result/result_type.h"

DEFINE_int32(instance_num, cuttlefish::GetInstance(),
             "Which instance to read the configs from");
DEFINE_int32(modem_num, 0, "Which modem to send command to");
DEFINE_int32(identifier, 1,
             "The identifier type that was disclosed. See "
             "android.hardware.radio.network.CellularIdentifier");
DEFINE_int32(protocol_message, 1,
             "The protocol message of the disclosure. See "
             "android.hardware.radio.network.NasProtocolMessage");
DEFINE_bool(is_emergency, false,
            "Whether or not this disclosure occurred during an emergency call");
DEFINE_string(plmn, "001001",
              "The PLMN of the network on which the identifier was disclosed");

namespace cuttlefish {
namespace {

void SendDisclosure(Writer& out) {
  std::string command =
      fmt::format("REM{}{}", FLAGS_modem_num,
                  GetATCommand(FLAGS_plmn, FLAGS_identifier,
                               FLAGS_protocol_message, FLAGS_is_emergency));

  VLOG(0) << "Attempting to send command: " << command;

  Result<void, int> write_res = WriteExact(out, command);
  if (!write_res.has_value()) {
    LOG(FATAL) << "Failed to write data: " << write_res.error();
  }
}

int SendIdDisclosureMain(int argc, char** argv) {
  LogToStderr();
  google::ParseCommandLineFlags(&argc, &argv, true);

  auto config = CuttlefishConfig::Get();
  if (!config) {
    LOG(FATAL) << "Failed to obtain config object";
  }

  auto cf_config = config->ForInstance(FLAGS_instance_num);
  std::string socket_name =
      fmt::format("modem_simulator{}", cf_config.modem_simulator_host_id());

  LOG(INFO) << "Connecting over local socket: " << socket_name;
  Result<Fd, int> modem_simulator_fd =
      Fd::SocketLocalClient(socket_name, true, SOCK_STREAM);
  if (!modem_simulator_fd.has_value()) {
    LOG(FATAL) << "Failed to connect to modem simulator: "
               << modem_simulator_fd.error();
  }

  SendDisclosure(*modem_simulator_fd);

  return 0;
}

}  // namespace
}  // namespace cuttlefish

int main(int argc, char** argv) {
  return cuttlefish::SendIdDisclosureMain(argc, argv);
}
