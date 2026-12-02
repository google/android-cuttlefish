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

#include "cuttlefish/host/commands/cvd/cli/commands/x86_fsrm_workaround.h"

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#include <stddef.h>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/host/libs/avb/android_version.h"
#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

bool HostHasIntelFsrm() {
#if defined(__x86_64__) || defined(__i386__)
  unsigned int eax = 0;
  unsigned int ebx = 0;
  unsigned int ecx = 0;
  unsigned int edx = 0;
  // "GenuineIntel" in EBX, EDX, ECX; leaf 7 required for FSRM (EDX bit 4).
  constexpr unsigned int kGenu = 0x756e6547u;
  constexpr unsigned int kInei = 0x49656e69u;
  constexpr unsigned int kNtel = 0x6c65746eu;
  if (!__get_cpuid(0, &eax, &ebx, &ecx, &edx) || eax < 7 || ebx != kGenu ||
      edx != kInei || ecx != kNtel) {
    return false;
  }
  constexpr unsigned int kCpuid7EdxFsrm = 1u << 4;
  return __get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) &&
         (edx & kCpuid7EdxFsrm) != 0;
#else
  return false;
#endif
}

bool IsAndroidSOrT(ReadFilesystem& fs, const absl::string_view boot_img_path) {
  const Result<std::string> ver = ReadAndroidVersion(fs, boot_img_path);
  if (!ver.has_value()) {
    VLOG(1) << "Failed to read Android version from '" << boot_img_path
            << "': " << ver.error();
    return false;
  }
  const absl::string_view major =
      absl::string_view(*ver).substr(0, ver->find('.'));
  return major == "12" || major == "13";
}

struct TokenSpan {
  size_t start;
  size_t end;
};

std::string AppendClearCpuidFsrm(const absl::string_view existing) {
  // Scan tokens like Linux next_arg() so whitespace and clearcpuid= inside
  // double quotes are preserved, and only the last clearcpuid= token is edited
  // (Linux cmdline_find_option() honors only the last occurrence).
  std::optional<TokenSpan> last_token;
  size_t i = 0;
  while (i < existing.size()) {
    while (i < existing.size() &&
           absl::ascii_isspace(static_cast<unsigned char>(existing[i]))) {
      ++i;
    }
    if (i >= existing.size()) {
      break;
    }
    const size_t start = i;
    bool in_quote = false;
    while (i < existing.size() &&
           (in_quote ||
            !absl::ascii_isspace(static_cast<unsigned char>(existing[i])))) {
      if (existing[i] == '"') {
        in_quote = !in_quote;
      }
      ++i;
    }
    const absl::string_view token = existing.substr(start, i - start);
    if (absl::StartsWith(token, "clearcpuid=")) {
      last_token = TokenSpan{.start = start, .end = i};
    }
  }

  if (!last_token.has_value()) {
    if (absl::StripAsciiWhitespace(existing).empty()) {
      return "clearcpuid=580";
    }
    const absl::string_view sep =
        absl::ascii_isspace(static_cast<unsigned char>(existing.back())) ? ""
                                                                         : " ";
    return absl::StrCat(existing, sep, "clearcpuid=580");
  }

  const absl::string_view token =
      existing.substr(last_token->start, last_token->end - last_token->start);
  const absl::string_view raw_bits = absl::StripPrefix(token, "clearcpuid=");
  const bool quoted =
      raw_bits.size() >= 2 && raw_bits.front() == '"' && raw_bits.back() == '"';
  const absl::string_view bits =
      quoted ? raw_bits.substr(1, raw_bits.size() - 2) : raw_bits;
  if (Contains(absl::StrSplit(bits, ','), "580")) {
    return std::string(existing);
  }
  const absl::string_view suffix =
      (bits.empty() || bits.back() == ',') ? "580" : ",580";
  const size_t insert_pos = quoted ? last_token->end - 1 : last_token->end;
  return absl::StrCat(existing.substr(0, insert_pos), suffix,
                      existing.substr(insert_pos));
}

}  // namespace

Result<void> ApplyX86FsrmWorkaround(std::vector<std::string>& subcmd_args,
                                    const LocalInstanceGroup& group,
                                    ReadFilesystem& fs) {
  if (!HostHasIntelFsrm()) {
    return {};
  }

  std::vector<std::string> copy = subcmd_args;
  std::string vm_manager;
  std::string boot_image;
  std::string sys_dir;
  CF_EXPECT(ConsumeFlags({GflagsCompatFlag("vm_manager", vm_manager),
                          GflagsCompatFlag("boot_image", boot_image),
                          GflagsCompatFlag("system_image_dir", sys_dir)},
                         copy));
  for (const absl::string_view vmm : absl::StrSplit(vm_manager, ',')) {
    if (!vmm.empty() && !absl::EqualsIgnoreCase(vmm, "crosvm")) {
      return {};
    }
  }

  const std::vector<absl::string_view> boots = absl::StrSplit(boot_image, ',');
  const std::string& product_out =
      sys_dir.empty() ? group.ProductOutPath() : sys_dir;
  const std::vector<absl::string_view> dirs = absl::StrSplit(product_out, ',');
  bool is_s_or_t = false;
  for (size_t i = 0; i < std::max<size_t>(1, group.Instances().size()); ++i) {
    const absl::string_view boot = boots[i < boots.size() ? i : 0];
    const absl::string_view dir = dirs[i < dirs.size() ? i : 0];
    const std::string path =
        (!boot.empty() && boot != "unset")
            ? std::string(boot)
            : ((!dir.empty() && dir != "unset") ? absl::StrCat(dir, "/boot.img")
                                                : "");
    if (!path.empty() && IsAndroidSOrT(fs, path)) {
      is_s_or_t = true;
      break;
    }
  }
  if (!is_s_or_t) {
    return {};
  }

  std::vector<std::string> updated = subcmd_args;
  std::string extra_cmdline;
  CF_EXPECT(ConsumeFlags(
      {GflagsCompatFlag("extra_kernel_cmdline", extra_cmdline)}, updated));
  const std::string merged = AppendClearCpuidFsrm(extra_cmdline);
  LOG(INFO) << "Intel FSRM host running Android 12/13 crosvm guest; passing "
               "--extra_kernel_cmdline="
            << merged;
  updated.push_back(absl::StrCat("--extra_kernel_cmdline=", merged));
  subcmd_args = std::move(updated);
  return {};
}

}  // namespace cuttlefish
