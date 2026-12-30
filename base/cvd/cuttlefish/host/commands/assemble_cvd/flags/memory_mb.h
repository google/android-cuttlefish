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

#pragma once

#include <vector>

#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// QEMU's ARM virt machine places RAM starting at 0x40000000 (1 GiB). 32-bit
// ARM U-Boot stores ram_size and ram_top in 32-bit ulong, so sizes above
// 3072 MiB wrap ram_top past 4 GiB into unmapped/MMIO space (and 4096 MiB
// wraps ram_size to 0).
inline constexpr int kMaxArm32QemuMemoryMb = 3072;

class MemoryMbFlag : public FlagBase<int> {
 public:
  static Result<MemoryMbFlag> FromGlobalGflags(
      const std::vector<GuestConfig>& guest_configs);
  static Result<MemoryMbFlag> FromGlobalGflags(
      const std::vector<GuestConfig>& guest_configs,
      const ArgsWithAppliedConfig& applied_args,
      const VmManagerFlag& vm_manager);
  ~MemoryMbFlag() override = default;

 private:
  explicit MemoryMbFlag(std::vector<int> flag_values, bool is_default,
                        std::vector<bool> is_default_values);
};

}  // namespace cuttlefish
