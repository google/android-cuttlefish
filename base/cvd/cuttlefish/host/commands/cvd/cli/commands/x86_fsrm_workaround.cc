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
#include "bootimg.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/assemble_cvd/boot_image/boot_image.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/host/libs/avb/android_version.h"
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

bool IsAndroidSOrT(ReaderSeeker& boot_img,
                   const absl::string_view boot_img_path) {
  const Result<std::string> ver = ReadAndroidVersion(boot_img);
  if (!ver.has_value()) {
    VLOG(1) << "Failed to read Android version from '" << boot_img_path
            << "': " << ver.error();
    return false;
  }
  const absl::string_view major =
      absl::string_view(*ver).substr(0, ver->find('.'));
  return major == "12" || major == "13";
}

uint16_t ReadLe16(const unsigned char* const bytes, const size_t offset) {
  return static_cast<uint16_t>(bytes[offset]) |
         static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset + 1]) << 8);
}

// Checks the Linux x86 boot protocol header (Documentation/arch/x86/boot.rst):
// - 0x202 (4B): magic "HdrS"
// - 0x206 (2B LE): protocol version (>= 0x020c for xloadflags)
// - 0x236 (2B LE): xloadflags bit 0 (XLF_KERNEL_64)
bool IsX86_64BzImage(const ReaderSeeker& kernel) {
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
  return absl::string_view(raw, 4) == "HdrS" &&
         ReadLe16(bytes, 0x206 - kHeaderOffset) >= kMinXloadflagsVersion &&
         (ReadLe16(bytes, 0x236 - kHeaderOffset) & kXlfKernel64) != 0;
}

bool IsX86_64KernelImage(std::unique_ptr<ReaderSeeker> file) {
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
    return IsX86_64BzImage(kernel);
  }
  return IsX86_64BzImage(*file);
}

}  // namespace

std::vector<KernelCmdlineArg> ParseKernelCmdline(
    const absl::string_view cmdline) {
  std::vector<KernelCmdlineArg> args;
  size_t i = 0;
  while (i < cmdline.size()) {
    while (i < cmdline.size() &&
           absl::ascii_isspace(static_cast<unsigned char>(cmdline[i]))) {
      ++i;
    }
    if (i >= cmdline.size()) {
      break;
    }
    const size_t start = i;
    bool in_quote = false;
    while (i < cmdline.size() &&
           (in_quote ||
            !absl::ascii_isspace(static_cast<unsigned char>(cmdline[i])))) {
      if (cmdline[i] == '"') {
        in_quote = !in_quote;
      }
      ++i;
    }
    const absl::string_view token = cmdline.substr(start, i - start);
    const size_t eq = token.find('=');
    const size_t quote = token.find('"');
    if (eq == absl::string_view::npos || quote < eq) {
      args.push_back(KernelCmdlineArg{.key = std::string(token)});
      continue;
    }
    const absl::string_view raw_val = token.substr(eq + 1);
    const bool quoted =
        raw_val.size() >= 2 && raw_val.front() == '"' && raw_val.back() == '"';
    const absl::string_view val =
        quoted ? raw_val.substr(1, raw_val.size() - 2) : raw_val;
    args.push_back(KernelCmdlineArg{.key = std::string(token.substr(0, eq)),
                                    .value = std::string(val),
                                    .quoted = quoted});
  }
  return args;
}

std::string FormatKernelCmdline(const std::vector<KernelCmdlineArg>& args) {
  std::string out;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) {
      out.push_back(' ');
    }
    absl::StrAppend(&out, args[i].key);
    if (args[i].value.has_value()) {
      absl::StrAppend(&out, "=", args[i].quoted ? "\"" : "", *args[i].value,
                      args[i].quoted ? "\"" : "");
    }
  }
  return out;
}

std::string AppendClearCpuidFsrm(const absl::string_view existing) {
  // Linux cmdline_find_option() honors only the last occurrence.
  std::vector<KernelCmdlineArg> args = ParseKernelCmdline(existing);
  KernelCmdlineArg* last = nullptr;
  for (KernelCmdlineArg& arg : args) {
    if (arg.key == "clearcpuid" && arg.value.has_value()) {
      last = &arg;
    }
  }
  if (last == nullptr) {
    args.push_back(KernelCmdlineArg{.key = "clearcpuid", .value = "580"});
    return FormatKernelCmdline(args);
  }
  if (Contains(absl::StrSplit(*last->value, ','), "580")) {
    return FormatKernelCmdline(args);
  }
  const absl::string_view sep =
      (last->value->empty() || last->value->back() == ',') ? "" : ",";
  absl::StrAppend(&*last->value, sep, "580");
  return FormatKernelCmdline(args);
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
    const std::string path =
        (!boot.empty() && boot != "unset")
            ? std::string(boot)
            : ((!dir.empty() && dir != "unset") ? absl::StrCat(dir, "/boot.img")
                                                : "");
    if (path.empty()) {
      continue;
    }
    Result<std::unique_ptr<ReaderSeeker>> boot_file = fs.OpenReadOnly(path);
    if (!boot_file.has_value() || *boot_file == nullptr) {
      VLOG(1) << "Failed to open boot image '" << path << "'";
      continue;
    }
    if (!IsAndroidSOrT(**boot_file, path)) {
      continue;
    }
    std::unique_ptr<ReaderSeeker> kernel_file;
    if (!kernel.empty() && kernel != "unset") {
      Result<std::unique_ptr<ReaderSeeker>> opened = fs.OpenReadOnly(kernel);
      if (!opened.has_value()) {
        VLOG(1) << "Failed to open kernel image '" << kernel << "'";
        continue;
      }
      kernel_file = std::move(*opened);
    } else {
      kernel_file = std::move(*boot_file);
    }
    if (IsX86_64KernelImage(std::move(kernel_file))) {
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
  LOG(INFO) << "Intel FSRM host running Android 12/13 x86_64 crosvm guest; "
               "passing --extra_kernel_cmdline="
            << merged;
  updated.push_back(absl::StrCat("--extra_kernel_cmdline=", merged));
  subcmd_args = std::move(updated);
  return {};
}

}  // namespace cuttlefish
