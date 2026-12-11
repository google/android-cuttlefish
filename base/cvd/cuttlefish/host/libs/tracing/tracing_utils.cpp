/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include "cuttlefish/host/libs/tracing/tracing_utils.h"

#include <pthread.h>
#include <stdint.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

#include <filesystem>
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_format.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

constexpr char kTracingSocketPathEnv[] = "CUTTLEFISH_TRACING_SOCKET_PATH";
constexpr char kTracingParentFlowIdEnv[] = "CUTTLEFISH_TRACING_PARENT_FLOW_ID";

uint64_t GetProcessId() { return getpid(); }

std::string_view GetProcessName() {
  static const absl::NoDestructor<std::string> kCached([]() {
    const Result<std::string> result = ReadFileContents("/proc/self/cmdline");
    if (!result.has_value()) {
      return std::string();
    }
    const std::string& cmdline = *result;
    const std::string binary_fullpath = cmdline.substr(0, cmdline.find('\0'));
    return std::filesystem::path(binary_fullpath).filename().string();
  }());
  return *kCached;
}

uint64_t GetThreadId() {
#ifdef __linux__
  // Avoid glibc's gettid() wrapper, which may be absent in older/internal libc
  // builds (b/456374254).
  return static_cast<uint64_t>(syscall(SYS_gettid));
#elif defined(__APPLE__)
  uint64_t tid = 0;
  pthread_threadid_np(nullptr, &tid);
  return tid;
#else
  return static_cast<uint64_t>(getpid());
#endif
}

std::string GetCurrentThreadName(const uint64_t tid) {
  std::string name = "Unknown";
#ifdef __linux__
  char buffer[16] = {0};
  if (pthread_getname_np(pthread_self(), buffer, sizeof(buffer)) == 0) {
    name = std::string(buffer);
  }
#endif
  return absl::StrFormat("%s (tid %d)", name, tid);
}

}  // namespace cuttlefish
