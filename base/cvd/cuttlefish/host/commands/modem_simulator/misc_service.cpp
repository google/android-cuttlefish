//
// Copyright (C) 2020 The Android Open Source Project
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

#include "cuttlefish/host/commands/modem_simulator/misc_service.h"

#include <stdint.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/host/commands/modem_simulator/channel_monitor.h"
#include "cuttlefish/host/commands/modem_simulator/client.h"
#include "cuttlefish/host/commands/modem_simulator/command_parser.h"
#include "cuttlefish/host/commands/modem_simulator/device_config.h"
#include "cuttlefish/host/commands/modem_simulator/modem_service.h"
#include "cuttlefish/host/commands/modem_simulator/thread_looper.h"
#include "cuttlefish/posix/readlink.h"
#include "cuttlefish/posix/realpath.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

// Characters that Android NitzData splits NITZ tokens on ([/:,+-]), excluding
// '/' which %CTZV encodes as '!'. '-' would also invert positive UTC offsets
// because NitzData.parse checks indexOf('-') across the full string.
constexpr absl::string_view kNitzDisallowedTzChars = "+-:,";

std::optional<absl::string_view> ExtractZoneInfoSuffix(absl::string_view path) {
  constexpr absl::string_view kZoneInfo = "zoneinfo/";
  const auto pos = path.rfind(kZoneInfo);
  if (pos == absl::string_view::npos) {
    return std::nullopt;
  }
  return path.substr(pos + kZoneInfo.size());
}

}  // namespace

MiscService::MiscService(int32_t service_id, ChannelMonitor* channel_monitor,
                         ThreadLooper* thread_looper)
    : ModemService(service_id, this->InitializeCommandHandlers(),
                   channel_monitor, thread_looper) {
  ParseTimeZone();
}

std::string MiscService::SanitizeTimeZone(absl::string_view zone) {
  const absl::string_view trimmed = absl::StripAsciiWhitespace(zone);
  if (trimmed.empty() || trimmed.find_first_of(kNitzDisallowedTzChars) !=
                             absl::string_view::npos) {
    return "";
  }
  std::string result(trimmed);
  // "/" is treated as a separator by Android NitzData, replace all occurrences.
  std::replace(result.begin(), result.end(), '/', '!');
  return result;
}

std::string MiscService::ReadHostTimeZone(const std::string& timezone_file,
                                          const std::string& localtime_path) {
  std::ifstream ifs =
      modem::DeviceConfig::open_ifstream_crossplat(timezone_file.c_str());
  if (ifs.is_open()) {
    std::string line;
    if (std::getline(ifs, line)) {
      const absl::string_view trimmed = absl::StripAsciiWhitespace(line);
      if (!trimmed.empty()) {
        return SanitizeTimeZone(trimmed);
      }
    }
  }
  // Many hosts (e.g. gLinux / Cloudtop) have no /etc/timezone and only an
  // /etc/localtime symlink into zoneinfo.
  if (Result<std::string, int> target = ReadLink(localtime_path);
      target.has_value()) {
    if (auto zone = ExtractZoneInfoSuffix(*target); zone.has_value()) {
      return SanitizeTimeZone(*zone);
    }
  }
  if (Result<std::string, int> canonical_target = RealPath(localtime_path);
      canonical_target.has_value()) {
    if (auto zone = ExtractZoneInfoSuffix(*canonical_target);
        zone.has_value()) {
      return SanitizeTimeZone(*zone);
    }
  }
  return "";
}

void MiscService::ParseTimeZone() {
#if defined(__linux__)
  timezone_ = ReadHostTimeZone("/etc/timezone", "/etc/localtime");
#endif
}

void MiscService::SetTimeZone(std::string timezone) {
  timezone_ = SanitizeTimeZone(timezone);
}

std::vector<CommandHandler> MiscService::InitializeCommandHandlers() {
  std::vector<CommandHandler> command_handlers = {
      /* initializeCallback */
      CommandHandler("E0Q0V1",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("S0=0",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+CMEE=1",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+CMOD=0",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+CSSN=0,1",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+COLP=0",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+CSCS=\"HEX\"",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),
      CommandHandler("+CMGF=0",
                     [this](const Client& client) {
                       this->HandleCommandDefaultSupported(client);
                     }),

      CommandHandler("+CGSN",
                     [this](const Client& client, std::string& cmd) {
                       this->HandleGetIMEI(client, cmd);
                     }),
      CommandHandler("+REMOTETIMEUPDATE",
                     [this](const Client& client, std::string& cmd) {
                       this->HandleTimeUpdate(client, cmd);
                     }),
  };
  return (command_handlers);
}

void MiscService::HandleGetIMEI(const Client& client, std::string& command) {
  const std::string identityGsmImei = "867400022047199";
  const std::string identityGsmSvn = "01";
  const std::string information = "modem simulator";

  std::vector<std::string> responses;

  if (command == "AT+CGSN") {
    responses.push_back(identityGsmImei);
  } else {
    CommandParser cmd(command);
    cmd.SkipPrefix();
    int snt = cmd.GetNextInt();
    switch (snt) {
      case 0:  // SN: IMEI and more information provided by manufacturers
        responses.push_back(identityGsmImei + information);
        break;
      case 1:  // IMEI
        responses.push_back(identityGsmImei);
        break;
      case 2:  // IMEI and software version number
        responses.push_back(identityGsmImei + identityGsmSvn);
        break;
      case 3:  // Software version number
        responses.push_back(identityGsmSvn);
        break;
      default:  // Default IMEI
        responses.push_back(identityGsmImei);
        break;
    }
  }

  responses.push_back("OK");
  client.SendCommandResponse(responses);
}

void MiscService::HandleTimeUpdate(const Client& client, std::string& command) {
  (void)client;
  (void)command;
  TimeUpdate();
}

long MiscService::TimeZoneOffset(time_t* utctime) {
  struct tm local = *std::localtime(utctime);
  time_t local_time = std::mktime(&local);
  struct tm gmt = *std::gmtime(utctime);
  // mktime() converts struct tm according to local timezone.
  time_t gmt_time = std::mktime(&gmt);
  return (long)difftime(local_time, gmt_time);
}

std::string MiscService::FormatTimeUpdate(const std::tm& gm_time,
                                          long tz_offset_seconds, int is_dst,
                                          absl::string_view timezone) {
  // Timezone offset is in number of quarter-hours
  auto tzdiff = tz_offset_seconds / (15 * 60);

  std::stringstream ss;
  ss << "%CTZV: " << std::setfill('0') << std::setw(2) << gm_time.tm_year % 100
     << "/" << std::setfill('0') << std::setw(2) << gm_time.tm_mon + 1 << "/"
     << std::setfill('0') << std::setw(2) << gm_time.tm_mday << ":"
     << std::setfill('0') << std::setw(2) << gm_time.tm_hour << ":"
     << std::setfill('0') << std::setw(2) << gm_time.tm_min << ":"
     << std::setfill('0') << std::setw(2) << gm_time.tm_sec
     << (tzdiff >= 0 ? '+' : '-') << (tzdiff >= 0 ? tzdiff : -tzdiff) << ":"
     << is_dst << ":" << timezone;
  return ss.str();
}

void MiscService::TimeUpdate() {
  auto now = std::time(0);

  auto local_time = *std::localtime(&now);
  auto gm_time = *std::gmtime(&now);

  SendUnsolicitedCommand(FormatTimeUpdate(gm_time, TimeZoneOffset(&now),
                                          local_time.tm_isdst, timezone_));
}

}  // namespace cuttlefish
