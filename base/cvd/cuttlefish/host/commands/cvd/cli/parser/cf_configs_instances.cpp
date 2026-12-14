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

#include "cuttlefish/host/commands/cvd/cli/parser/cf_configs_instances.h"

#include <string>
#include <utility>
#include <vector>

#include "cuttlefish/host/commands/cvd/cli/parser/cf_configs_common.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_boot_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_connectivity_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_disk_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_graphics_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_media_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_security_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_streaming_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_time_keeping_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/instance/cf_vm_configs.h"
#include "cuttlefish/host/commands/cvd/cli/parser/load_config.pb.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

namespace {

using cvd::config::EnvironmentSpecification;
using cvd::config::Instance;

std::string ConfigFlag(const Instance& instance) {
  if (instance.has_config()) {
    return instance.config();
  }
  return "";
}

std::vector<std::string> GenerateConfigFlags(
    const EnvironmentSpecification& cfg) {
  for (const auto& instance : cfg.instances()) {
    if (instance.has_config() && !instance.config().empty()) {
      return std::vector<std::string>{
          GenerateInstanceFlag("config", cfg, ConfigFlag)};
    }
  }
  return {};
}

}  // namespace

Result<std::vector<std::string>> GenerateInstancesFlags(
    const EnvironmentSpecification& cfg) {
  std::vector<std::string> res = CF_EXPECT(GenerateBootFlags(cfg));
  res = MergeResults(std::move(res), GenerateDiskFlags(cfg));
  res = MergeResults(std::move(res), CF_EXPECT(GenerateGraphicsFlags(cfg)));
  res = MergeResults(std::move(res), GenerateSecurityFlags(cfg));
  res = MergeResults(std::move(res), GenerateStreamingFlags(cfg));
  res = MergeResults(std::move(res), CF_EXPECT(GenerateVmFlags(cfg)));
  res = MergeResults(std::move(res), GenerateConnectivityFlags(cfg));
  res = MergeResults(std::move(res), CF_EXPECT(GenerateMediaFlags(cfg)));
  res = MergeResults(std::move(res), CF_EXPECT(GenerateTimeKeepingFlags(cfg)));
  res = MergeResults(std::move(res), GenerateConfigFlags(cfg));
  return res;
}

}  // namespace cuttlefish
