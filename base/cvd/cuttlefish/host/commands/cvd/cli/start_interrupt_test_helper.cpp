//
// Copyright (C) 2026 The Android Open Source Project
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

#include <stdlib.h>

#include <iostream>
#include <string>
#include <unordered_map>

#include "absl/base/log_severity.h"
#include "absl/log/globals.h"
#include "absl/strings/str_cat.h"

#include "cuttlefish/host/commands/cvd/cli/command_request.h"
#include "cuttlefish/host/commands/cvd/cli/commands/start.h"
#include "cuttlefish/host/commands/cvd/cli/selector/selector_common_parser.h"
#include "cuttlefish/host/commands/cvd/instances/instance_database.h"
#include "cuttlefish/host/commands/cvd/instances/instance_manager.h"
#include "cuttlefish/host/commands/cvd/instances/lock/instance_lock.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

Result<void> RunChild() {
  absl::SetStderrThreshold(absl::LogSeverityAtLeast::kInfo);
  const char* root_env = getenv("CF_START_INTERRUPT_TEST_ROOT");
  CF_EXPECT(root_env != nullptr, "CF_START_INTERRUPT_TEST_ROOT not set");
  const std::string root(root_env);
  const std::string slot_dir = absl::StrCat(root, "/slot");

  InstanceLockFileManager lock_manager(absl::StrCat(root, "/locks/"));
  InstanceDatabase instance_db(absl::StrCat(root, "/instance_database.binpb"));
  InstanceManager manager(&lock_manager, instance_db,
                          absl::StrCat(root, "/per_user"));

  const std::unordered_map<std::string, std::string> env = {
      {"HOME", slot_dir},
      {"ANDROID_HOST_OUT", slot_dir},
      {"ANDROID_PRODUCT_OUT", slot_dir},
      {"PATH", "/usr/bin:/bin"},
      {"TERM", "xterm-256color"},
  };
  CommandRequest request = CF_EXPECT(
      CommandRequestBuilder()
          .SetEnv(env)
          .AddArguments({"cvd", "start", "--daemon=false"})
          .SetSelectorOptions(selector::SelectorOptions{.group_name = "cvd_1"})
          .Build());

  CvdStartCommandHandler handler(manager);
  CF_EXPECT(handler.Handle(request));
  return {};
}

}  // namespace
}  // namespace cuttlefish

int main() {
  const cuttlefish::Result<void> result = cuttlefish::RunChild();
  if (!result.has_value()) {
    std::cerr << result.error() << "\n";
    return 1;
  }
  return 0;
}
