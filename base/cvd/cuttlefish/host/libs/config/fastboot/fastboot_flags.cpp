/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include "cuttlefish/host/libs/config/fastboot/fastboot_flags.h"

#include <ostream>
#include <string>
#include <vector>

#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kName[] = "proxy_fastboot";
constexpr char kHelp[] = "Enstablish fastboot TCP proxy";

}  // namespace

Result<FastbootConfig> ParseFastbootFlags(std::vector<std::string>& args) {
  FastbootConfig config;
  bool proxy_fastboot = config.ProxyFastboot();
  const Flag proxy_fastboot_flag = GflagsCompatFlag(kName, proxy_fastboot);
  CF_EXPECT(ConsumeFlags({proxy_fastboot_flag}, args),
            "Failed to parse proxy_fastboot config flags");
  config.SetProxyFastboot(proxy_fastboot);
  return config;
}

void WriteFastbootFlagsHelpXml(const FastbootConfig& config,
                               std::ostream& out) {
  bool proxy_fastboot = config.ProxyFastboot();
  const Flag proxy_fastboot_flag =
      GflagsCompatFlag(kName, proxy_fastboot).Help(kHelp);
  WriteGflagsCompatXml({proxy_fastboot_flag}, out);
}

}  // namespace cuttlefish
