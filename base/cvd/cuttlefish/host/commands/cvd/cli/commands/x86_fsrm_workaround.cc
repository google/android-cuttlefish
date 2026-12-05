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
#include <stdint.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "bootimg.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/assemble_cvd/boot_image/boot_image.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/io/read_exact.h"
#include "cuttlefish/io/read_window_view.h"
#include "cuttlefish/io/reader_seeker.h"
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

uint16_t ReadLe16(const unsigned char* const bytes, const size_t offset) {
  return static_cast<uint16_t>(bytes[offset]) |
         static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

// Checks the Linux x86 boot protocol header (Documentation/arch/x86/boot.rst):
// - 0x202 (4B): magic "HdrS"
// - 0x206 (2B LE): protocol version (>= 0x020c for xloadflags)
// - 0x20e (2B LE): kernel_version (offset from 0x200 to UTS_RELEASE string)
// - 0x236 (2B LE): xloadflags bit 0 (XLF_KERNEL_64)
bool IsAffectedX86_64BzImage(const ReaderSeeker& kernel) {
  constexpr uint64_t kHeaderOffset = 0x202;
  constexpr size_t kHeaderBytes = 0x238 - kHeaderOffset;
  char raw[kHeaderBytes];
  if (!PReadExact(kernel, raw, sizeof(raw), kHeaderOffset).has_value()) {
    return false;
  }
  const unsigned char* const bytes =
      reinterpret_cast<const unsigned char*>(raw);
  constexpr uint16_t kMinXloadflagsVersion = 0x020c;
  constexpr uint16_t kXlfKernel64 = 1u << 0;
  if (absl::string_view(raw, 4) != "HdrS" ||
      ReadLe16(bytes, 0x206 - kHeaderOffset) < kMinXloadflagsVersion ||
      (ReadLe16(bytes, 0x236 - kHeaderOffset) & kXlfKernel64) == 0) {
    return false;
  }
  const uint16_t ver_off = ReadLe16(bytes, 0x20e - kHeaderOffset);
  if (ver_off == 0) {
    return false;
  }
  char ver[32];
  const Result<uint64_t, int> n =
      kernel.PRead(ver, sizeof(ver), uint64_t{0x200} + ver_off);
  if (!n.has_value() || *n == 0) {
    return false;
  }
  absl::string_view uts(ver, static_cast<size_t>(*n));
  uts = uts.substr(0, uts.find('\0'));
  return IsAffectedX86FsrmKernelVersion(uts);
}

bool IsAffectedX86_64KernelImage(std::unique_ptr<ReaderSeeker> file) {
  if (file == nullptr) {
    return false;
  }
  char magic[BOOT_MAGIC_SIZE];
  if (PReadExact(*file, magic, sizeof(magic), 0).has_value() &&
      absl::string_view(magic, sizeof(magic)) ==
          absl::string_view(BOOT_MAGIC, BOOT_MAGIC_SIZE)) {
    const Result<BootImage> boot = BootImage::Read(std::move(file));
    if (!boot.has_value()) {
      VLOG(1) << "Failed to parse boot image header: " << boot.error();
      return false;
    }
    const ReadWindowView kernel = boot->Kernel();
    return IsAffectedX86_64BzImage(kernel);
  }
  return IsAffectedX86_64BzImage(*file);
}

}  // namespace

bool IsAffectedX86FsrmKernelVersion(const absl::string_view uts_release) {
  const size_t dot = uts_release.find('.');
  if (dot == absl::string_view::npos) {
    return false;
  }
  const absl::string_view major_str = uts_release.substr(0, dot);
  const absl::string_view after_dot = uts_release.substr(dot + 1);
  const absl::string_view minor_str =
      after_dot.substr(0, after_dot.find_first_not_of("0123456789"));
  int major = 0;
  int minor = 0;
  if (major_str.find_first_not_of("0123456789") != absl::string_view::npos ||
      !absl::SimpleAtoi(major_str, &major) ||
      !absl::SimpleAtoi(minor_str, &minor)) {
    return false;
  }
  return (major == 5 && minor >= 6) || (major == 6 && minor < 4);
}

std::string AppendClearCpuidFsrm(const absl::string_view existing) {
  // Linux __cmdline_find_option() splits on whitespace and honors the last hit.
  std::vector<std::string> tokens = absl::StrSplit(
      existing, absl::ByAnyChar(" \t\r\n\f\v"), absl::SkipEmpty());
  std::string* last = nullptr;
  for (std::string& tok : tokens) {
    if (absl::StartsWith(tok, "clearcpuid=")) {
      last = &tok;
    }
  }
  if (last == nullptr) {
    tokens.push_back("clearcpuid=580");
  } else {
    const absl::string_view vals = absl::StripPrefix(*last, "clearcpuid=");
    if (!Contains(absl::StrSplit(vals, ','), "580")) {
      absl::StrAppend(last, (vals.empty() || vals.back() == ',') ? "" : ",",
                      "580");
    }
  }
  return absl::StrJoin(tokens, " ");
}

Result<void> ApplyX86FsrmWorkaround(std::vector<std::string>& subcmd_args,
                                    const LocalInstanceGroup& group,
                                    ReadFilesystem& fs) {
  if (!HostHasIntelFsrm()) {
    return {};
  }

  std::vector<std::string> copy = subcmd_args;
  std::string vm_manager;
  std::string boot_image;
  std::string kernel_path;
  std::string sys_dir;
  CF_EXPECT(ConsumeFlags({GflagsCompatFlag("vm_manager", vm_manager),
                          GflagsCompatFlag("boot_image", boot_image),
                          GflagsCompatFlag("kernel_path", kernel_path),
                          GflagsCompatFlag("system_image_dir", sys_dir)},
                         copy));
  for (const absl::string_view vmm : absl::StrSplit(vm_manager, ',')) {
    if (!vmm.empty() && !absl::EqualsIgnoreCase(vmm, "crosvm")) {
      return {};
    }
  }

  const std::vector<absl::string_view> boots = absl::StrSplit(boot_image, ',');
  const std::vector<absl::string_view> kernels =
      absl::StrSplit(kernel_path, ',');
  const std::string& product_out =
      sys_dir.empty() ? group.ProductOutPath() : sys_dir;
  const std::vector<absl::string_view> dirs = absl::StrSplit(product_out, ',');
  bool needs_workaround = false;
  for (size_t i = 0; i < std::max<size_t>(1, group.Instances().size()); ++i) {
    const absl::string_view boot = boots[i < boots.size() ? i : 0];
    const absl::string_view kernel = kernels[i < kernels.size() ? i : 0];
    const absl::string_view dir = dirs[i < dirs.size() ? i : 0];
    std::string path;
    if (!kernel.empty() && kernel != "unset") {
      path = std::string(kernel);
    } else if (!boot.empty() && boot != "unset") {
      path = std::string(boot);
    } else if (!dir.empty() && dir != "unset") {
      path = absl::StrCat(dir, "/boot.img");
    }
    if (path.empty()) {
      continue;
    }
    Result<std::unique_ptr<ReaderSeeker>> file = fs.OpenReadOnly(path);
    if (!file.has_value() || *file == nullptr) {
      VLOG(1) << "Failed to open kernel/boot image '" << path << "'";
      continue;
    }
    if (IsAffectedX86_64KernelImage(std::move(*file))) {
      needs_workaround = true;
      break;
    }
  }
  if (!needs_workaround) {
    return {};
  }

  std::vector<std::string> updated = subcmd_args;
  std::string extra_cmdline;
  CF_EXPECT(ConsumeFlags(
      {GflagsCompatFlag("extra_kernel_cmdline", extra_cmdline)}, updated));
  const std::string merged = AppendClearCpuidFsrm(extra_cmdline);
  LOG(INFO) << "Intel FSRM host running x86_64 Linux 5.6-6.3 crosvm guest; "
               "passing --extra_kernel_cmdline="
            << merged;
  updated.push_back(absl::StrCat("--extra_kernel_cmdline=", merged));
  subcmd_args = std::move(updated);
  return {};
}

}  // namespace cuttlefish
