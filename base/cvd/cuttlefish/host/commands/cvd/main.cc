/*
 * Copyright (C) 2021 The Android Open Source Project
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

#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "android-base/file.h"
#include "fmt/format.h"

#include "cuttlefish/ansi_codes/should_color.h"
#include "cuttlefish/ansi_codes/terminal_colors.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/files/ensure_owned_directory_exists.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/cvd/cli/log_files.h"
#include "cuttlefish/host/commands/cvd/cvd.h"
#include "cuttlefish/host/commands/cvd/instances/instance_database.h"
#include "cuttlefish/host/commands/cvd/instances/instance_manager.h"
#include "cuttlefish/host/commands/cvd/instances/lock/instance_lock.h"
#include "cuttlefish/host/commands/cvd/utils/common.h"
#include "cuttlefish/host/commands/cvd/version/version.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/host/libs/tracing/tracing_session.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/process/envp_to_map.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"
// TODO(315772518) Re-enable once metrics send is reenabled
// #include "cuttlefish/host/commands/cvd/metrics/cvd_metrics_api.h"

extern char** environ;

namespace cuttlefish {
namespace {

/**
 * Extracts --verbosity value if ever exist in the entire commandline args
 *
 * Note that this will also pick up from the subtool arguments:
 *  e.g. cvd start --verbosity=DEBUG
 *
 */
LogSeverity CvdVerbosityOption(std::vector<std::string>& all_args) {
  std::string verbosity_flag_value;
  std::vector<Flag> verbosity_flag{
      GflagsCompatFlag("verbosity", verbosity_flag_value)};
  if (!ConsumeFlags(verbosity_flag, all_args).has_value()) {
    LOG(ERROR) << "Verbosity flag parsing failed, so use the default value.";
    return LogSeverity::Info;
  }
  if (verbosity_flag_value.empty()) {
    return LogSeverity::Info;
  }
  Result<LogSeverity> to_severity_res = ToSeverity(verbosity_flag_value);
  if (!to_severity_res.has_value()) {
    return LogSeverity::Info;
  }
  LogSeverity verbosity = *to_severity_res;
  // Set environment variables to the requested verbosity for subcommands and
  // subprocesses to use.
  if (int res = setenv(kConsoleSeverityEnvVar, verbosity_flag_value.c_str(), 1);
      res) {
    PLOG(ERROR) << "Failed to set console log severity environment variable";
  }
  if (int res = setenv(kFileSeverityEnvVar, verbosity_flag_value.c_str(), 1);
      res) {
    PLOG(ERROR) << "Failed to set file log severity environment variable";
  }
  return verbosity;
}

Result<void> EnsureCvdDirectoriesExist() {
  // This is accessed by all users.
  CF_EXPECT(EnsureDirectoryExists(CvdDir(), 01777));
  // These hold the per-user instance database and CLI logs.
  CF_EXPECT(EnsureOwnedDirectoryExists(PerUserDir(), 0750));
  CF_EXPECT(EnsureOwnedDirectoryExists(CvdUserLogDir(), 0750));

  return {};
}

/**
 * Increase the file descriptor limit for this process and its descendants.
 *
 * Crosvm tends to use many file descriptors, especially when running in sandbox
 * mode, sometimes exceeding the default limit.
 */
void IncreaseFileLimit() {
  struct rlimit old_lim;
  // Get old limits
  if (getrlimit(RLIMIT_NOFILE, &old_lim) != 0) {
    LOG(WARNING) << "Unable to get file limit (" << StrError()
                 << "), virtual devices may not work properly if the limit is "
                    "set too low";
    return;
  }
  VLOG(1) << "Old limits -> soft limit= " << old_lim.rlim_cur << "\t"
          << " hard limit= " << old_lim.rlim_max;
  // Set new value
  old_lim.rlim_cur = old_lim.rlim_max;
  // Set limits
  if (setrlimit(RLIMIT_NOFILE, &old_lim) != 0) {
    LOG(WARNING) << "Unable to set file limit (" << StrError()
                 << "), virtual devices may not work properly if the limit is "
                    "set too low";
  }
}

Result<bool> IsTracingReqested(std::vector<std::string>& all_args) {
  bool tracing_requested = false;
  std::vector<Flag> flags{GflagsCompatFlag("trace", tracing_requested)};
  CF_EXPECT(ConsumeFlags(flags, all_args));
  return tracing_requested;
}

Result<void> CvdMain(std::vector<std::string> all_args) {
  std::unique_ptr<TracingSession> tracing_session;
  if (CF_EXPECT(IsTracingReqested(all_args))) {
    tracing_session =
        CF_EXPECT(TracingSession::StartBlocking(absl::Seconds(10)));
  }
  CF_TRACE("CvdMain");
  if (!isatty(0)) {
    LOG(INFO) << GetVersionIds().ToString();
  }
  CF_EXPECT(EnsureCvdDirectoriesExist());

  CF_EXPECT(!all_args.empty());

  auto env = EnvpToMap(environ);
  // TODO(315772518) Re-enable once metrics send is skipped in a env
  // without network support
  // CvdMetrics::SendCvdMetrics(all_args);

  if (android::base::Basename(all_args[0]) == "fetch_cvd") {
    // Convert `fetch_cvd args...` into `cvd fetch args...`
    all_args[0] = "fetch";
    all_args.insert(all_args.begin(), "cvd");
  }

  IncreaseFileLimit();

  InstanceDatabase instance_db(InstanceDatabasePath());
  std::optional<InstanceLockFileManager> instance_lockfile_manager;
#ifdef __linux__
  constexpr bool kHasHostResourcesLocks = true;
#else
  constexpr bool kHasHostResourcesLocks = false;
#endif
  if (kHasHostResourcesLocks && !InSandbox()) {
    instance_lockfile_manager.emplace(InstanceLocksPath());
  }
  InstanceManager instance_manager(
      instance_lockfile_manager ? &*instance_lockfile_manager : nullptr,
      instance_db);
  Cvd cvd(instance_manager);
  if (android::base::Basename(all_args[0]) == "cvd") {
    CF_EXPECT(cvd.HandleCvdCommand(all_args, env));
    return {};
  }
  CF_EXPECT(cvd.HandleCommand(all_args, env, {}));

  return {};
}

/**
 * Returns the URL as a colored string
 *
 * If stderr is not terminal, no color.
 * If stderr is a tty, tries to use ".deb" file color
 * If .deb is not available in LS_COLORS, uses .zip
 * color. If none are available, use a default color that
 * is red.
 */
std::string ColoredUrl(const std::string& url) {
  if (!ShouldColorStderr()) {
    return url;
  }
  std::string coloring_prefix = "\033[01;31m";
  std::string output;
  auto ls_colors = StringFromEnv("LS_COLORS", "");
  std::vector<absl::string_view> colors_vec =
      absl::StrSplit(ls_colors, ':', absl::SkipEmpty());
  std::unordered_map<std::string, std::string> colors;
  for (const auto& color_entry : colors_vec) {
    std::vector<absl::string_view> tokenized =
        absl::StrSplit(color_entry, '=', absl::SkipEmpty());
    if (tokenized.size() != 2) {
      continue;
    }
    colors.emplace(tokenized.front(), tokenized.back());
  }

  absl::Cleanup return_action = [&coloring_prefix, url, &output]() {
    static constexpr char kRestoreColor[] = "\033[0m";
    output = fmt::format("{}{}{}", coloring_prefix, url, kRestoreColor);
  };
  auto deb_color_itr = colors.find("*.deb");
  auto zip_color_itr = colors.find("*.zip");
  if (deb_color_itr == colors.end() && zip_color_itr == colors.end()) {
    return output;
  }
  coloring_prefix = fmt::format(
      "{}{}m", "\033[",
      (deb_color_itr == colors.end() ? colors["*.zip"] : colors["*.deb"]));
  return output;
}

std::optional<std::string> InitializeLogs(std::vector<std::string>& all_args) {
  LogSeverity verbosity = CvdVerbosityOption(all_args);
  MetadataLevel metadata_level =
      isatty(0) ? MetadataLevel::ONLY_MESSAGE : MetadataLevel::FULL;

  std::vector<std::string> log_files;
  if (EnsureCvdDirectoriesExist().has_value()) {
    log_files.push_back(GetCvdLogFileName(CvdUserLogDir()));
  } else {
    std::cerr << "File logging disabled, could not create " << CvdUserLogDir()
              << std::endl;
  }
  LogToStderrAndFiles(log_files, "", metadata_level, verbosity);

  if (!log_files.empty()) {
    (void)PruneLogsDirectory(CvdUserLogDir());
  }

  return log_files.empty() ? std::optional<std::string>() : log_files[0];
}

}  // namespace

}  // namespace cuttlefish

int main(int argc, char** argv) {
  srand(time(NULL));

  std::vector<std::string> all_args(argv, argv + argc);

  std::optional<std::string> log_file = cuttlefish::InitializeLogs(all_args);

  cuttlefish::Result<void> result = cuttlefish::CvdMain(std::move(all_args));
  if (result.has_value()) {
    return 0;
  } else if (log_file.has_value() && isatty(2)) {
    VLOG(0) << result.error();
    cuttlefish::TerminalColors colors(cuttlefish::ShouldColorStderr());
    std::cerr << colors.Red() << "'cvd' encountered an error." << colors.Reset()
              << " Please see '" << colors.Cyan() << *log_file << colors.Reset()
              << "' for the complete failure report.\n";
  } else {
    // TODO: we should not print the stack trace, instead, we should rely on
    // each handler to print the error message directly in the client's
    // std::cerr. We print the stack trace only in the verbose mode.
    std::cerr << result.error().FormatForEnv(isatty(STDERR_FILENO))
              << std::endl;
    // TODO(kwstephenkim): better coloring
    constexpr char kUserReminder[] =
        R"(    If the error above is unclear, please copy the text and `cvd version` output into an issue at:)";
    constexpr char kCuttlefishBugUrl[] = "http://go/cuttlefish-bug";
    std::cerr << std::endl << kUserReminder << std::endl;
    std::cerr << "        " << cuttlefish::ColoredUrl(kCuttlefishBugUrl)
              << std::endl
              << std::endl;
  }
  return -1;
}
