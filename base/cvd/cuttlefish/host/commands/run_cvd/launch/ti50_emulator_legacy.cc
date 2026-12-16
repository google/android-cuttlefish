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

// Legacy Ti50 emulator support for older 3-stage `ti50-emulator-kernel`
// bundles. This code is no longer used on any new standalone `ti50a-emulator`
// build and only exists to support older branches.

#include "cuttlefish/host/commands/run_cvd/launch/ti50_emulator_legacy.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>  // IWYU pragma: keep: SOL_SOCKET, SO_RCVTIMEO
#include <sys/time.h>    // IWYU pragma: keep: struct timeval

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/wait_for_unix_socket.h"
#include "cuttlefish/host/commands/run_cvd/launch/log_tee_creator.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/ti50_emulator.h"
#include "cuttlefish/host/libs/feature/command_source.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/io/read_exact.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kControlSocketName[] = "control_sock";
constexpr std::chrono::seconds kSocketTimeout(30);

Result<void> SetReceiveTimeout(Fd& fd, std::chrono::seconds timeout) {
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/time.h>
  const struct timeval tv = {.tv_sec = timeout.count(), .tv_usec = 0};
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/socket.h>
  CF_EXPECTF(fd.SetSockOpt(SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0,
             "Failed to set SO_RCVTIMEO: {}", fd.StrError());
  return {};
}

Result<void> ResetGpio(const std::string& gpio_sock) {
#ifdef __linux__
  CF_EXPECT(
      WaitForUnixSocket(gpio_sock, static_cast<int>(kSocketTimeout.count())));
#else
  (void)gpio_sock;
  return CF_ERR("Cannot start the ti50 emulator outside of Linux.");
#endif
  // Emulator polls the socket at 100 ms intervals before initializing.
  std::this_thread::sleep_for(std::chrono::seconds(1));

  Fd cl = CF_EXPECT(Fd::SocketLocalClient(gpio_sock, false, SOCK_STREAM),
                    "Failed to connect to gpioPltRst");
  CF_EXPECT(WriteExact(cl, "1"));
  LOG(INFO) << "ti50 emulator: reset GPIO!";
  return {};
}

Result<void> InitializeTpm(const std::string& fifo_sock) {
#ifdef __linux__
  CF_EXPECT(
      WaitForUnixSocket(fifo_sock, static_cast<int>(kSocketTimeout.count())));
#else
  (void)fifo_sock;
  return CF_ERR("Cannot start the ti50 emulator outside of Linux.");
#endif

  Fd cl = CF_EXPECT(Fd::SocketLocalClient(fifo_sock, false, SOCK_STREAM),
                    "Failed to connect to direct_tpm_fifo");
  CF_EXPECT(SetReceiveTimeout(cl, kSocketTimeout));

  static constexpr uint32_t kMaxRetryCount = 5;
  static constexpr uint32_t kMaxTpmResponseSize = 4096;
  static constexpr size_t kHeaderSize = 6;
  // TPM2_Startup with SU_CLEAR.
  static constexpr std::array<uint8_t, 12> kTpm2StartupCmd = {
      0x80, 0x01, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x01, 0x44, 0x00, 0x00};
  static constexpr std::array<uint8_t, 10> kExpectedResponse = {
      0x80, 0x01, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00};

  for (uint32_t i = 0; i < kMaxRetryCount; ++i) {
    CF_EXPECT(WriteExact(cl, kTpm2StartupCmd.data(), kTpm2StartupCmd.size()));

    std::array<uint8_t, kHeaderSize> resp_header = {};
    CF_EXPECT(ReadExact(cl, reinterpret_cast<char*>(resp_header.data()),
                        resp_header.size()),
              "failed to read TPM2_startup response header");
    const uint32_t response_size =
        (static_cast<uint32_t>(resp_header[2]) << 24) |
        (static_cast<uint32_t>(resp_header[3]) << 16) |
        (static_cast<uint32_t>(resp_header[4]) << 8) |
        static_cast<uint32_t>(resp_header[5]);
    CF_EXPECT_GE(response_size, static_cast<uint32_t>(kHeaderSize),
                 "TPM2_startup response size smaller than header");
    CF_EXPECT_LE(response_size, kMaxTpmResponseSize,
                 "TPM2_startup response size exceeds maximum");

    const uint32_t body_size = response_size - kHeaderSize;
    std::vector<uint8_t> resp_body(body_size);
    CF_EXPECT(
        ReadExact(cl, reinterpret_cast<char*>(resp_body.data()), body_size),
        "failed to read TPM2_startup response body");

    if (response_size == kExpectedResponse.size() &&
        std::equal(resp_header.begin(), resp_header.end(),
                   kExpectedResponse.begin()) &&
        std::equal(resp_body.begin(), resp_body.end(),
                   kExpectedResponse.begin() + kHeaderSize)) {
      LOG(INFO) << "TPM initialized successfully for Ti50";
      return {};
    }
    LOG(INFO) << "Unexpected TPM2_startup response (size=" << response_size
              << "); retrying";
    if (i + 1 < kMaxRetryCount) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
    }
  }
  return CF_ERR("Failed to initialize Ti50 emulator");
}

}  // namespace

LegacyTi50Emulator::LegacyTi50Emulator(
    const CuttlefishConfig::InstanceSpecific& instance, LogTeeCreator& log_tee,
    Fd ctrl_sock)
    : instance_(instance),
      log_tee_(log_tee),
      ctrl_sock_(std::move(ctrl_sock)) {}

Result<std::unique_ptr<LegacyTi50Emulator>> LegacyTi50Emulator::Create(
    const CuttlefishConfig::InstanceSpecific& instance,
    LogTeeCreator& log_tee) {
  Fd ctrl_sock;
  if (!instance.ti50_emulator().empty()) {
    ctrl_sock = CF_EXPECT(
        Fd::SocketLocalServer(instance.PerInstancePath(kControlSocketName),
                              false, SOCK_STREAM, 0777));
    CF_EXPECT(SetReceiveTimeout(ctrl_sock, kSocketTimeout));
  }
  return std::unique_ptr<LegacyTi50Emulator>(
      new LegacyTi50Emulator(instance, log_tee, std::move(ctrl_sock)));
}

Result<std::vector<MonitorCommand>> LegacyTi50Emulator::Commands() {
  if (!Enabled()) {
    LOG(ERROR) << "ti50 emulator is not enabled";
    return {};
  }

#ifndef __linux__
  return CF_ERR("Cannot start the ti50 emulator outside of Linux.");
#endif

  Command command(instance_.ti50_emulator());
  command.AddParameter("-s");
  command.AddParameter("--control_socket=",
                       instance_.PerInstancePath(kControlSocketName));
  command.AddParameter("-p=", PerInstanceTi50Path(instance_));

  std::vector<MonitorCommand> commands;
  commands.emplace_back(CF_EXPECT(log_tee_.CreateFullLogTee(command, "ti50")));
  commands.emplace_back(std::move(command));
  return commands;
}

std::string LegacyTi50Emulator::Name() const { return "LegacyTi50Emulator"; }

bool LegacyTi50Emulator::Enabled() const {
  return !instance_.ti50_emulator().empty();
}

Result<void> LegacyTi50Emulator::WaitForAvailability() {
  if (!Enabled()) {
    return {};
  }
  CF_EXPECT(ctrl_sock_.IsOpen(), "Ti50 control socket is not open");
  Fd sock =
      CF_EXPECT(Fd::Accept(ctrl_sock_), "Failed to accept Ti50 control socket");
  CF_EXPECT(SetReceiveTimeout(sock, kSocketTimeout));

  static constexpr absl::string_view kExpectedReady = "READY";
  char buf[kExpectedReady.size()] = {};
  CF_EXPECT(ReadExact(sock, buf, sizeof(buf)),
            "Failed to read READY from Ti50 control socket");
  CF_EXPECT_EQ(absl::string_view(buf, sizeof(buf)), kExpectedReady,
               "Ti50 emulator should return 'READY'");

  CF_EXPECT(ResetGpio(PerInstanceTi50Path(instance_, "gpioPltRst")));
  CF_EXPECT(InitializeTpm(PerInstanceTi50Path(instance_, "direct_tpm_fifo")));
  return {};
}

std::unordered_set<SetupFeature*> LegacyTi50Emulator::Dependencies() const {
  return {};
}

Result<void> LegacyTi50Emulator::ResultSetup() { return {}; }

}  // namespace cuttlefish
