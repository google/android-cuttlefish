/*
 * Copyright (C) 2018 The Android Open Source Project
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

#include <dirent.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <future>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/command_util/runner/defs.h"
#include "cuttlefish/host/libs/command_util/util.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// Historically, stop_cvd returned an error code everytime it had to fallback to
// killing the instance process groups. If sending the kill signal failed the
// returned exit code would have the third bit set.
constexpr int kFallbackErrorBit = 1 << 2;

std::set<std::string> FallbackDirs() {
  std::set<std::string> paths;
  std::string parent_path = StringFromEnv("HOME", ".");
  paths.insert(parent_path + "/cuttlefish_assembly");

  std::unique_ptr<DIR, int (*)(DIR*)> dir(opendir(parent_path.c_str()),
                                          closedir);
  if (!dir) {
    return paths;
  }

  for (auto entity = readdir(dir.get()); entity != nullptr;
       entity = readdir(dir.get())) {
    std::string subdir(entity->d_name);
    if (!absl::StartsWith(subdir, "cuttlefish_runtime.")) {
      continue;
    }
    paths.insert(parent_path + "/" + subdir);
  }
  return paths;
}

std::set<std::string> DirsForInstance(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance,
    const bool include_assembly_dir) {
  std::set<std::string> dirs = {
      instance.instance_dir(),
      instance.instance_uds_dir(),
  };
  if (include_assembly_dir) {
    dirs.insert(config.assembly_dir());
  }
  return dirs;
}

// Gets a set of the possible process groups of a previous launch
std::set<pid_t> GetCandidateProcessGroups(const std::set<std::string>& dirs) {
  Command cmd("lsof");
  cmd.AddParameter("-t");
  for (const auto& dir : dirs) {
    cmd.AddParameter("+D");
    cmd.AddParameter(dir);
  }
  std::string stdout_str;
  RunWithManagedStdio(std::move(cmd), nullptr, &stdout_str, nullptr);
  std::set<pid_t> ret{};
  for (absl::string_view line :
       absl::StrSplit(stdout_str, '\n', absl::SkipEmpty())) {
    int64_t pid = 0;
    if (!absl::SimpleAtoi(line, &pid)) {
      continue;
    }
    pid_t pgid = getpgid(static_cast<pid_t>(pid));
    if (pgid < 0) {
      LOG(ERROR) << "Unable to get process group of " << pid << ": "
                 << StrError();
      continue;
    }
    ret.insert(pgid);
  }
  // The process group of stop_cvd should not be killed
  ret.erase(getpgrp());
  // When stop_cvd runs in its own process group (e.g., launched by cvd with
  // InGroup(true)), also spare its parent's process group so FallBackStop
  // does not SIGKILL cvd while it holds open log files under the runtime
  // directory (e.g., in the monitor view).
  if (const pid_t parent_pgid = getpgid(getppid()); parent_pgid >= 0) {
    ret.erase(parent_pgid);
  }
  return ret;
}

int FallBackStop(const std::set<std::string>& dirs) {
  auto exit_code = 0;

  auto process_groups = GetCandidateProcessGroups(dirs);
  for (auto pgid : process_groups) {
    LOG(INFO) << "Sending SIGKILL to process group " << pgid;
    auto retval = killpg(pgid, SIGKILL);
    if (retval < 0) {
      LOG(ERROR) << "Failed to kill process group " << pgid << ": "
                 << StrError();
      exit_code |= kFallbackErrorBit;
    }
  }

  return exit_code;
}

Result<void> CleanStopInstance(
    const CuttlefishConfig::InstanceSpecific& instance_config,
    const int32_t wait_for_launcher) {
  SharedFD monitor_socket = CF_EXPECT(
      GetLauncherMonitorFromInstance(instance_config, wait_for_launcher));

  LOG(INFO) << "Requesting stop";
  CF_EXPECT(RunLauncherAction(monitor_socket, LauncherAction::kStop,
                              wait_for_launcher));

  LOG(INFO) << "Successfully stopped device " << instance_config.instance_name()
            << ": " << instance_config.adb_ip_and_port();
  return {};
}

int StopInstance(const CuttlefishConfig& config,
                 const CuttlefishConfig::InstanceSpecific& instance,
                 const int32_t wait_for_launcher,
                 const bool include_assembly_dir) {
  const Result<void> result = CleanStopInstance(instance, wait_for_launcher);
  if (!result.has_value()) {
    LOG(ERROR) << "Clean stop failed: " << result.error();
    return FallBackStop(DirsForInstance(
        config, instance, /*include_assembly_dir=*/include_assembly_dir));
  }

  return 0;
}

struct FlagVaules {
  int32_t wait_for_launcher;
  bool clear_instance_dirs;
  std::vector<unsigned> instance_nums;
  bool helpxml;
};

FlagVaules GetFlagValues(int argc, char** argv) {
  int32_t wait_for_launcher = 5;
  bool clear_instance_dirs = false;
  std::vector<unsigned> instance_nums;
  std::vector<Flag> flags;
  flags.emplace_back(
      GflagsCompatFlag("wait_for_launcher", wait_for_launcher)
          .Help("How many seconds to wait for the launcher to respond to the "
                "status command. A value of zero means wait indefinitely"));
  flags.emplace_back(
      GflagsCompatFlag("clear_instance_dirs", clear_instance_dirs)
          .Help("If provided, deletes the instance dir after attempting to "
                "stop each instance."));
  flags.emplace_back(
      GflagsCompatFlag("instance_nums", instance_nums)
          .Help("Comma-separated list of instance numbers to stop."));
  flags.emplace_back(HelpFlag(flags));
  bool helpxml = false;
  flags.emplace_back(HelpXmlFlag(flags, std::cout, helpxml));
  std::vector<std::string> args(argv + 1, argv + argc);  // Skip argv[0]
  Result<void> parse_res =
      ConsumeFlags(flags, args, {.fail_on_unexpected_argument = true});
  CHECK(parse_res.has_value() || helpxml)
      << "Could not process command line flags.";

  return {wait_for_launcher, clear_instance_dirs, instance_nums, helpxml};
}

int StopCvdMain(const int32_t wait_for_launcher, const bool clear_instance_dirs,
                const std::vector<unsigned>& instance_nums) {
  auto config = CuttlefishConfig::Get();
  if (!config) {
    LOG(ERROR) << "Failed to obtain config object";
    return FallBackStop(FallbackDirs());
  }

  const std::set<unsigned> instance_ids(instance_nums.begin(),
                                        instance_nums.end());

  int exit_code = 0;
  const std::vector<CuttlefishConfig::InstanceSpecific> instances =
      config->Instances();

  if (!instance_ids.empty() && !instances.empty()) {
    unsigned first_instance_id;
    if (absl::SimpleAtoi(instances[0].id(), &first_instance_id)) {
      if (instance_ids.count(first_instance_id) > 0 &&
          instance_ids.size() < instances.size()) {
        LOG(ERROR) << "Stopping the first instance (ID: " << first_instance_id
                   << ") is not allowed while other instances are remaining. "
                   << "Stop the entire group instead.";
        return 1;
      }
    }
  }

  bool stopping_all_instances = instance_ids.empty();
  if (!stopping_all_instances && !instances.empty()) {
    stopping_all_instances = true;
    for (const CuttlefishConfig::InstanceSpecific& instance : instances) {
      unsigned id = 0;
      if (!absl::SimpleAtoi(instance.id(), &id) ||
          instance_ids.count(id) == 0) {
        stopping_all_instances = false;
        break;
      }
    }
  }

  std::vector<std::future<int>> exit_state_futures;
  exit_state_futures.reserve(instances.size());
  for (const CuttlefishConfig::InstanceSpecific& instance : instances) {
    unsigned id;
    if (!absl::SimpleAtoi(instance.id(), &id)) {
      LOG(ERROR) << "Failed to parse instance ID \"" << instance.id()
                 << "\" as unsigned";
      exit_code |= 1;
      continue;
    }
    if (!instance_ids.empty() && instance_ids.count(id) == 0) {
      continue;
    }
    std::future<int> exit_code_from_thread = std::async(
        std::launch::async,
        [&instance, &config, &wait_for_launcher, &clear_instance_dirs,
         stopping_all_instances]() -> int {
          const int exit_status =
              StopInstance(*config, instance, wait_for_launcher,
                           /*include_assembly_dir=*/stopping_all_instances);
          if (clear_instance_dirs && DirectoryExists(instance.instance_dir())) {
            LOG(INFO) << "Deleting instance dir " << instance.instance_dir();
            if (!RecursivelyRemoveDirectory(instance.instance_dir())
                     .has_value()) {
              LOG(ERROR) << "Unable to rmdir " << instance.instance_dir();
            }
          }
          return exit_status;
        });
    exit_state_futures.push_back(std::move(exit_code_from_thread));
  }
  for (auto& exit_status : exit_state_futures) {
    exit_code |= exit_status.get();
  }
  return exit_code;
}

}  // namespace
}  // namespace cuttlefish

int main(int argc, char** argv) {
  const auto [wait_for_launcher, clear_instance_dirs, instance_nums, helpxml] =
      cuttlefish::GetFlagValues(argc, argv);
  cuttlefish::LogToStderr();

  if (helpxml) {
    /*
     * b/269925398
     *
     * CHECK(false) should not be executed if --helpxml is given.
     * The return code does not have to be the same. It is good if
     * CHECK(false) and --helpxml return the same return code.
     */
    return 134;
  }

  return cuttlefish::StopCvdMain(wait_for_launcher, clear_instance_dirs,
                                 instance_nums);
}
