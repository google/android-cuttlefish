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

#include "cuttlefish/host/libs/config/secure_env_weaver.h"

#include <stddef.h>
#include <stdlib.h>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/known_paths.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/host/commands/cvd/utils/flags_collector.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/process/subprocess_options.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr absl::string_view kWeaverFlagName = "weaver_fd_out";

}  // namespace

bool SecureEnvSupportsWeaver(absl::string_view secure_env_path) {
  if (secure_env_path.empty() || !FileExists(std::string(secure_env_path))) {
    LOG(WARNING) << "secure_env binary '" << secure_env_path
                 << "' does not exist; assuming Weaver is unsupported";
    return false;
  }

  // `secure_env` calls DefaultSubprocessLogging() before parsing gflags, which
  // requires a readable CuttlefishConfig and an existing launcher log dir.
  std::string temp_dir = absl::StrCat(TempDir(), "/cf_secure_env_probe_XXXXXX");
  if (mkdtemp(temp_dir.data()) == nullptr) {
    LOG(WARNING) << "Failed to create temporary directory for probing '"
                 << secure_env_path << "': " << StrError();
    return false;
  }
  absl::Cleanup cleanup_temp_dir = [&temp_dir] {
    Result<void> remove_res = RecursivelyRemoveDirectory(temp_dir);
    if (!remove_res.has_value()) {
      LOG(WARNING) << "Failed to remove temporary directory '" << temp_dir
                   << "': " << remove_res.error();
    }
  };

  CuttlefishConfig probe_config;
  probe_config.set_root_dir(temp_dir);
  probe_config.ForInstance(1);
  const std::string log_dir =
      std::as_const(probe_config).ForInstance(1).PerInstanceLogPath("");
  Result<void> log_dir_res = EnsureDirectoryExists(log_dir);
  if (!log_dir_res.has_value()) {
    LOG(WARNING) << "Failed to create temporary log directory for probing '"
                 << secure_env_path << "': " << log_dir_res.error();
    return false;
  }
  const std::string config_path =
      absl::StrCat(temp_dir, "/cuttlefish_config.json");
  if (!probe_config.SaveToFile(config_path)) {
    LOG(WARNING) << "Failed to write temporary config for probing '"
                 << secure_env_path << "'";
    return false;
  }

  Command command{std::string(secure_env_path)};
  command.AddParameter("--helpxml");
  command.UnsetFromEnvironment(kCuttlefishConfigEnvVarName);
  command.AddEnvironmentVariable(kCuttlefishConfigEnvVarName, config_path);
  command.UnsetFromEnvironment(kCuttlefishInstanceEnvVarName);
  command.AddEnvironmentVariable(kCuttlefishInstanceEnvVarName, "1");

  std::string stdout_str;
  std::string stderr_str;
  int exit_code =
      RunWithManagedStdio(std::move(command), nullptr, &stdout_str, &stderr_str,
                          SubprocessOptions().Verbose(false));
  // gflags exits with status 1 for --helpxml.
  if (exit_code != 0 && exit_code != 1) {
    LOG(WARNING) << "Failed to probe '" << secure_env_path
                 << " --helpxml' (exit_code=" << exit_code
                 << "): " << stderr_str;
    return false;
  }

  // Strip any stray startup output before the XML declaration so tinyxml2 can
  // parse it, and guard substr() below against npos.
  const size_t xml_start = stdout_str.find("<?xml");
  if (xml_start == std::string::npos) {
    LOG(WARNING) << "No XML found in '" << secure_env_path
                 << " --helpxml' output";
    return false;
  }
  std::optional<std::vector<FlagInfo>> flags =
      CollectFlagsFromHelpxml(stdout_str.substr(xml_start));
  if (!flags.has_value()) {
    LOG(WARNING) << "Failed to parse '" << secure_env_path
                 << " --helpxml' output";
    return false;
  }

  return std::any_of(flags->begin(), flags->end(), [](const FlagInfo& flag) {
    return flag.Name() == kWeaverFlagName;
  });
}

}  // namespace cuttlefish
