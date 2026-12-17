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
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_security_configs.h"

#include <stddef.h>

#include <algorithm>
#include <string>
#include <vector>

#include "fmt/format.h"

#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/cvd/cli/parser/cf_configs_common.h"
#include "cuttlefish/host/commands/cvd/cli/parser/load_config.pb.h"

namespace cuttlefish {

namespace {

using cvd::config::EnvironmentSpecification;
using cvd::config::Instance;

std::string SerialNumber(const Instance& instance, size_t index) {
  if (instance.security().has_serial_number()) {
    return instance.security().serial_number();
  } else {
    return fmt::format("CUTTLEFISHCVD{:02d}", index + 1);
  }
}

bool UseRandomSerial(const Instance& instance) {
  if (instance.security().has_use_random_serial()) {
    return instance.security().use_random_serial();
  } else {
    return CF_DEFAULTS_USE_RANDOM_SERIAL;
  }
}

bool GuestEnforceSecurity(const Instance& instance) {
  if (instance.security().has_guest_enforce_security()) {
    return instance.security().guest_enforce_security();
  } else {
    return CF_DEFAULTS_GUEST_ENFORCE_SECURITY;
  }
}

bool EnableJcardSimulator(const Instance& instance) {
  if (instance.security().has_enable_jcard_simulator()) {
    return instance.security().enable_jcard_simulator();
  } else {
    return CF_DEFAULTS_ENABLE_JCARD_SIMULATOR;
  }
}

}  // namespace

std::vector<std::string> GenerateSecurityFlags(
    const EnvironmentSpecification& cfg) {
  std::vector<std::string> flags = {
      GenerateInstanceFlag("serial_number", cfg, SerialNumber),
      GenerateInstanceFlag("use_random_serial", cfg, UseRandomSerial),
      GenerateInstanceFlag("guest_enforce_security", cfg, GuestEnforceSecurity),
  };
  const bool has_jcard_simulator = std::any_of(
      cfg.instances().begin(), cfg.instances().end(), [](const Instance& ins) {
        return ins.security().has_enable_jcard_simulator();
      });
  if (has_jcard_simulator) {
    flags.push_back(GenerateInstanceFlag("enable_jcard_simulator", cfg,
                                         EnableJcardSimulator));
  }
  return flags;
}

}  // namespace cuttlefish
