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

#include "cuttlefish/host/commands/assemble_cvd/flags/memory_mb.h"

#include <stddef.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/guest_config_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

DEFINE_string(memory_mb, std::to_string(CF_DEFAULTS_MEMORY_MB),
              "Total amount of memory available for guest, MB.");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "memory_mb";

Result<FromGflags<int>> ParseGlobalMemoryMb() {
  const gflags::CommandLineFlagInfo flag_info =
      gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  return IntFromGlobalGflags(flag_info, kFlagName);
}

void CapMemoryMbForArm32Qemu(const std::vector<GuestConfig>& guest_configs,
                             const VmManagerFlag& vm_manager,
                             std::vector<int>& values) {
  if (!VmManagerIsQemu(vm_manager)) {
    return;
  }
  for (size_t i = 0; i < guest_configs.size(); ++i) {
    if (guest_configs[i].target_arch == Arch::Arm &&
        values[i] > kMaxArm32QemuMemoryMb) {
      // Compatibility workaround for prebuilt 32-bit ARM U-Boot binaries where
      // ram_size/ram_top are 32-bit ulong: capping with a warning avoids
      // breaking callers (such as config_phone.json or automated runners) that
      // pass 4096 MiB uniformly.
      LOG(WARNING) << "Capping memory_mb for instance " << i << " from "
                   << values[i] << " to " << kMaxArm32QemuMemoryMb
                   << " for 32-bit ARM QEMU guest to avoid 32-bit physical "
                      "address wrap above 4 GiB";
      values[i] = kMaxArm32QemuMemoryMb;
    }
  }
}

}  // namespace

Result<MemoryMbFlag> MemoryMbFlag::FromGlobalGflags(
    const std::vector<GuestConfig>& guest_configs) {
  FromGflags<int> result = CF_EXPECT(ParseGlobalMemoryMb());
  CF_EXPECT(ApplyGuestConfigDefaults(
      result, guest_configs, [](const GuestConfig& g) { return g.memory_mb; }));
  return MemoryMbFlag(std::move(result.values), result.is_default,
                      std::move(result.is_default_values));
}

Result<MemoryMbFlag> MemoryMbFlag::FromGlobalGflags(
    const std::vector<GuestConfig>& guest_configs,
    const ArgsWithAppliedConfig& applied_args,
    const VmManagerFlag& vm_manager) {
  FromGflags<int> result = CF_EXPECT(ParseGlobalMemoryMb());
  CF_EXPECT(ApplyGuestConfigDefaults(
      result, guest_configs, applied_args, kFlagName,
      [](const GuestConfig& g) { return g.memory_mb; }));
  CapMemoryMbForArm32Qemu(guest_configs, vm_manager, result.values);
  return MemoryMbFlag(std::move(result.values), result.is_default,
                      std::move(result.is_default_values));
}

MemoryMbFlag::MemoryMbFlag(std::vector<int> flag_values, bool is_default,
                           std::vector<bool> is_default_values)
    : FlagBase<int>(std::move(flag_values), is_default,
                    std::move(is_default_values)) {}

}  // namespace cuttlefish
