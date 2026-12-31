/*
 * Copyright (C) 2024 The Android Open Source Project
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

#include <syscall.h>

#include <string>

#include "sandboxed_api/sandbox2/policybuilder.h"

#include "cuttlefish/host/commands/process_sandboxer/policies.h"

namespace cuttlefish::process_sandboxer {

sandbox2::PolicyBuilder SecureEnvPolicy(const HostInfo& host) {
  std::string exe = host.HostToolExe("secure_env");
  return BaselinePolicy(host, exe)
      // ms-tpm-20-ref creates a NVChip file in the runtime directory
      .AddDirectory(host.runtime_dir, /* is_ro= */ false)
      .AddDirectory(host.log_dir, /* is_ro= */ false)
      .AddFile(host.cuttlefish_config_path)
      .AddFile(exe)  // to exec itself
      .AllowDup()
      .AllowFork()    // Something is using clone, not sure what
      .AllowGetIDs()  // For getuid
      .AllowMkdir()   // jcardsim_state directory
      .AllowRename()  // jcardsim_state atomic replace
      .AllowSafeFcntl()
      .AllowSelect()
      .AllowSyscall(__NR_accept)
      .AllowSyscall(__NR_execve)  // to exec itself
      .AllowSyscall(__NR_fsync)   // jcardsim_state durability
      // Something is using arguments not allowed by AllowGetRandom()
      .AllowSyscall(__NR_getrandom)
      .AllowSyscall(__NR_madvise)
      .AllowSyscall(__NR_socketpair)
      // statx not covered by AllowStat()
      .AllowSyscall(__NR_statx)
      .AllowSyscall(__NR_tgkill)
      .AllowTCGETS()
      .AllowTime()
      .AllowUnlink();  // keymint_secure_deletion_data, jcardsim .tmp
}

}  // namespace cuttlefish::process_sandboxer
