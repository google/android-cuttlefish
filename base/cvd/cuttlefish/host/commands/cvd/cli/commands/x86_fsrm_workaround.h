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

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "absl/strings/string_view.h"

#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

struct KernelCmdlineArg {
  std::string key;
  std::optional<std::string> value;
  bool quoted = false;

  bool operator==(const KernelCmdlineArg&) const = default;
};

// Decomposes a Linux kernel command line string into arguments while keeping
// double-quoted spans intact (matching Linux next_arg()).
std::vector<KernelCmdlineArg> ParseKernelCmdline(absl::string_view cmdline);
std::string FormatKernelCmdline(const std::vector<KernelCmdlineArg>& args);

// Appends bit 580 (X86_FEATURE_FSRM) to the last `clearcpuid=` parameter in
// `existing`, or appends `clearcpuid=580` if none is present.
std::string AppendClearCpuidFsrm(absl::string_view existing);

// On Intel hosts advertising FSRM (CPUID.(EAX=7,ECX=0):EDX[4]) launching an
// Android 12 (S) or 13 (T) x86_64 guest with crosvm, injects `clearcpuid=580`
// (X86_FEATURE_FSRM) into `--extra_kernel_cmdline` in `subcmd_args` (merging
// into the last `clearcpuid=` token if present). Works around the pre-6.4 Linux
// memmove_64.S crash when legacy crosvm leaves
// MSR_IA32_MISC_ENABLE.FAST_STRING=0.
Result<void> ApplyX86FsrmWorkaround(std::vector<std::string>& subcmd_args,
                                    const LocalInstanceGroup& group,
                                    ReadFilesystem& fs);

}  // namespace cuttlefish
