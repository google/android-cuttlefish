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

#include "cuttlefish/process/command.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/host/libs/tracing/tracing_process.h"
#include "cuttlefish/posix/temp_failure_retry.h"  // IWYU pragma: keep
#include "cuttlefish/process/envp_to_map.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/process/subprocess_options.h"
#include "cuttlefish/result/result.h"

#ifdef __linux__
#include <sys/prctl.h>
#endif

extern char** environ;

namespace cuttlefish {
namespace {

// If a redirected-to file descriptor was already closed, it's possible that
// some inherited file descriptor duped to this file descriptor and the redirect
// would override that. This function makes sure that doesn't happen.
bool validate_redirects(const std::map<Command::StdIoChannel, int>& redirects,
                        const std::map<SharedFD, int>& inherited_fds) {
  // Add the redirected IO channels to a set as integers. This allows converting
  // the enum values into integers instead of the other way around.
  std::set<int> int_redirects;
  for (const auto& entry : redirects) {
    int_redirects.insert(static_cast<int>(entry.first));
  }
  for (const auto& entry : inherited_fds) {
    auto dupped_fd = entry.second;
    if (int_redirects.count(dupped_fd)) {
      LOG(ERROR) << "Requested redirect of fd(" << dupped_fd
                 << ") conflicts with inherited FD.";
      return false;
    }
  }
  return true;
}

void do_redirects(const std::map<Command::StdIoChannel, int>& redirects) {
  for (const auto& entry : redirects) {
    auto std_channel = static_cast<int>(entry.first);
    auto fd = entry.second;
    TEMP_FAILURE_RETRY(dup2(fd, std_channel));
  }
}

std::vector<const char*> ToCharPointers(const std::vector<std::string>& vect) {
  std::vector<const char*> ret = {};
  for (const auto& str : vect) {
    ret.push_back(str.c_str());
  }
  ret.push_back(NULL);
  return ret;
}

std::vector<std::string> EnvMapToVector(
    const std::unordered_map<std::string, std::string>& env) {
  std::vector<std::string> entries;
  entries.reserve(env.size());
  for (const auto& [key, value] : env) {
    entries.emplace_back(absl::StrCat(key, "=", value));
  }
  return entries;
}

void AddTracingFlowToEnv(std::unordered_map<std::string, std::string>& env,
                         const std::string& short_name) {
  if (!IsTracingEnabled() ||
      !Contains(env, std::string(TracingSocketPathEnvVar()))) {
    return;
  }
  const std::optional<uint64_t> flow_id =
      TraceEmitOutgoingFlow(absl::StrCat("Spawn ", short_name));
  if (!flow_id.has_value()) {
    return;
  }
  env.insert_or_assign(std::string(TracingParentFlowIdEnvVar()),
                       absl::StrCat(*flow_id));
}
}  // namespace

Command::Command(std::string executable, SubprocessStopper stopper)
    : env_(EnvpToMap(environ)), subprocess_stopper_(stopper) {
  command_.emplace_back(std::move(executable));
}

Command::~Command() {
  // Close all inherited file descriptors
  for (const auto& entry : inherited_fds_) {
    close(entry.second);
  }
  // Close all redirected file descriptors
  for (const auto& entry : redirects_) {
    close(entry.second);
  }
}

void Command::BuildParameter(std::stringstream* stream, SharedFD shared_fd) {
  int fd;
  if (inherited_fds_.count(shared_fd)) {
    fd = inherited_fds_[shared_fd];
  } else {
    fd = shared_fd->Fcntl(F_DUPFD_CLOEXEC, 3);
    CHECK(fd >= 0) << "Could not acquire a new file descriptor: "
                   << shared_fd->StrError();
    inherited_fds_[shared_fd] = fd;
  }
  *stream << fd;
}

void Command::BuildParameter(std::stringstream* stream, Fd fd) {
  BuildParameter(stream, SharedFD(std::move(fd)));
}

void Command::BuildParameter(std::stringstream* stream, bool arg) {
  *stream << (arg ? "true" : "false");
}

Command& Command::AddEnvironmentVariable(absl::string_view env_var,
                                         absl::string_view value) & {
  env_.insert_or_assign(std::string(env_var), std::string(value));
  return *this;
}

Command Command::AddEnvironmentVariable(absl::string_view env_var,
                                        absl::string_view value) && {
  AddEnvironmentVariable(env_var, value);
  return std::move(*this);
}

Command& Command::UnsetFromEnvironment(absl::string_view env_var) & {
  env_.erase(std::string(env_var));
  return *this;
}

Command Command::UnsetFromEnvironment(absl::string_view env_var) && {
  return std::move(UnsetFromEnvironment(env_var));
}

Command& Command::AddParameter(std::string arg) & {
  command_.emplace_back(std::move(arg));
  return *this;
}

Command Command::AddParameter(std::string arg) && {
  AddParameter(std::move(arg));
  return std::move(*this);
}

Command& Command::RedirectStdIO(Command::StdIoChannel channel,
                                SharedFD shared_fd) & {
  CHECK(shared_fd->IsOpen());
  CHECK(redirects_.count(channel) == 0)
      << "Attempted multiple redirections of fd: " << static_cast<int>(channel);
  auto dup_fd = shared_fd->Fcntl(F_DUPFD_CLOEXEC, 3);
  CHECK(dup_fd >= 0) << "Could not acquire a new file descriptor: "
                     << shared_fd->StrError();
  redirects_[channel] = dup_fd;
  return *this;
}
Command Command::RedirectStdIO(Command::StdIoChannel channel,
                               SharedFD shared_fd) && {
  RedirectStdIO(channel, shared_fd);
  return std::move(*this);
}
Command& Command::RedirectStdIO(Command::StdIoChannel subprocess_channel,
                                Command::StdIoChannel parent_channel) & {
  Fd fd = Fd::Dup(static_cast<int>(parent_channel)).value_or(Fd());
  return RedirectStdIO(subprocess_channel, std::move(fd));
}
Command Command::RedirectStdIO(Command::StdIoChannel subprocess_channel,
                               Command::StdIoChannel parent_channel) && {
  RedirectStdIO(subprocess_channel, parent_channel);
  return std::move(*this);
}

Command& Command::SetWorkingDirectory(const std::string& path) & {
  SharedFD fd = Fd::Open(path, O_RDONLY | O_DIRECTORY).value_or(Fd());
  CHECK(fd->IsOpen()) << "Could not open \"" << path
                      << "\" dir fd: " << fd->StrError();
  return SetWorkingDirectory(fd);
}
Command Command::SetWorkingDirectory(const std::string& path) && {
  return std::move(SetWorkingDirectory(path));
}
Command& Command::SetWorkingDirectory(SharedFD dirfd) & {
  CHECK(dirfd->IsOpen()) << "Dir fd invalid: " << dirfd->StrError();
  working_directory_ = std::move(dirfd);
  return *this;
}
Command Command::SetWorkingDirectory(SharedFD dirfd) && {
  return std::move(SetWorkingDirectory(std::move(dirfd)));
}

Command& Command::AddPrerequisite(
    const std::function<Result<void>()>& prerequisite) & {
  prerequisites_.push_back(prerequisite);
  return *this;
}

Command Command::AddPrerequisite(
    const std::function<Result<void>()>& prerequisite) && {
  prerequisites_.push_back(prerequisite);
  return std::move(*this);
}

Subprocess Command::Start(SubprocessOptions options) const {
  auto cmd = ToCharPointers(command_);

  if (!options.Strace().empty()) {
    auto strace_args = {
        "/usr/bin/strace",
        "--daemonize",
        "--output-separately",  // Add .pid suffix
        "--follow-forks",
        "-o",  // Write to a separate file.
        options.Strace().c_str(),
    };
    cmd.insert(cmd.begin(), strace_args);
  }

  if (!validate_redirects(redirects_, inherited_fds_)) {
    return Subprocess(-1, {});
  }

  for (auto& prerequisite : prerequisites_) {
    auto prerequisiteResult = prerequisite();

    if (!prerequisiteResult.has_value()) {
      LOG(ERROR) << "Failed to check prerequisites: "
                 << prerequisiteResult.error();
      return Subprocess(-1, {});
    }
  }

  // Prepare the child environment and emit any outgoing trace flow in the
  // parent before fork(); copying/flattening and ToCharPointers allocate memory
  // so they can't be called in the child process.
  std::unordered_map<std::string, std::string> child_env = env_;
  AddTracingFlowToEnv(child_env, GetShortName());
  const std::vector<std::string> env_strings = EnvMapToVector(child_env);
  const std::vector<const char*> envp = ToCharPointers(env_strings);
  pid_t pid = fork();
  if (!pid) {
    // LOG(...) can't be used in the child process because it may block waiting
    // for other threads which don't exist in the child process.
#ifdef __linux__
    if (options.ExitWithParent()) {
      prctl(PR_SET_PDEATHSIG, SIGHUP);  // Die when parent dies
    }
#endif

    do_redirects(redirects_);

    if (options.InGroup()) {
      // This call should never fail (see SETPGID(2))
      if (setpgid(0, 0) != 0) {
        exit(-errno);
      }
    }
    for (const auto& entry : inherited_fds_) {
      if (fcntl(entry.second, F_SETFD, 0)) {
        exit(-errno);
      }
    }
    if (working_directory_->IsOpen()) {
      Result<void, int> fchdir_res = working_directory_->Fchdir();
      if (!fchdir_res.has_value()) {
        exit(-*fchdir_res.error());
      }
    }
    const char* executable = executable_ ? executable_->c_str() : cmd[0];
    environ = const_cast<char**>(envp.data());
    int rval = execvp(executable, const_cast<char* const*>(cmd.data()));
    // No need to check for error, execvp doesn't return on success.
    exit(rval);
  }
  if (pid == -1) {
    LOG(ERROR) << "fork failed (" << strerror(errno) << ")";
  }
  if (options.Verbose()) {  // "more verbose", and VLOG(0) > VLOG(1)
    VLOG(0) << "Started (pid: " << pid << "): " << cmd[0];
    for (int i = 1; cmd[i]; i++) {
      VLOG(0) << cmd[i];
    }
  } else {
    VLOG(1) << "Started (pid: " << pid << "): " << cmd[0];
    for (int i = 1; cmd[i]; i++) {
      VLOG(1) << cmd[i];
    }
  }
  return Subprocess(pid, subprocess_stopper_);
}

std::ostream& operator<<(std::ostream& out, const Command& command) {
  std::unordered_set<std::string> to_show{"HOME",
                                          "ANDROID_HOST_OUT",
                                          "ANDROID_SOONG_HOST_OUT",
                                          "ANDROID_PRODUCT_OUT",
                                          "CUTTLEFISH_CONFIG_FILE",
                                          "CUTTLEFISH_INSTANCE"};
  for (const auto& [key, value] : command.env_) {
    if (Contains(to_show, key)) {
      out << key << "=" << value << " ";
    }
  }
  return out << absl::StrJoin(command.command_, " ");
}

std::string Command::ToString() const {
  const std::vector<std::string> env_strings = EnvMapToVector(env_);
  std::vector<absl::string_view> elements;
  elements.reserve(command_.size() + env_strings.size());
  elements.insert(elements.end(), env_strings.begin(), env_strings.end());
  elements.insert(elements.end(), command_.begin(), command_.end());
  return absl::StrJoin(elements, " ");
}

std::string Command::AsBashScript(
    const std::string& redirected_stdio_path) const {
  CHECK(inherited_fds_.empty())
      << "Bash wrapper will not have inheritied file descriptors.";
  CHECK(redirects_.empty()) << "Bash wrapper will not have redirected stdio.";

  std::string contents =
      "#!/usr/bin/env bash\n\n" + absl::StrJoin(command_, " \\\n");
  if (!redirected_stdio_path.empty()) {
    contents += " &> " + AbsolutePath(redirected_stdio_path);
  }
  return contents;
}

}  // namespace cuttlefish
