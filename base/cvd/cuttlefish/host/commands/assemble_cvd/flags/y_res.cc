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

#include "cuttlefish/host/commands/assemble_cvd/flags/y_res.h"

#include <utility>
#include <vector>

#include "gflags/gflags.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/result/result.h"

// TODO(b/171305898): mark this as deprecated after multi-display is fully
// enabled.
DEFINE_string(y_res, "0", "Height of the screen in pixels");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "y_res";

}  // namespace

Result<YResFlag> YResFlag::FromGlobalGflags() {
  const gflags::CommandLineFlagInfo flag_info =
      gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  FromGflags<int> result = CF_EXPECT(IntFromGlobalGflags(flag_info, kFlagName));
  CF_EXPECT(!result.values.empty());
  return YResFlag(std::move(result.values), result.is_default,
                  std::move(result.is_default_values));
}

YResFlag::YResFlag(std::vector<int> flag_values, bool is_default,
                   std::vector<bool> is_default_values)
    : FlagBase<int>(std::move(flag_values), is_default,
                    std::move(is_default_values)) {}

}  // namespace cuttlefish
