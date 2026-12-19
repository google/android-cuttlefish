/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/flags/blank_data_image_mb.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "gflags/gflags.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/parser.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

DEFINE_string(blank_data_image_mb, CF_DEFAULTS_BLANK_DATA_IMAGE_MB,
              "The size of the blank data image to generate, MB.");

namespace cuttlefish {
namespace {

constexpr char kFlagName[] = "blank_data_image_mb";

}  // namespace

Result<BlankDataImageMbFlag> BlankDataImageMbFlag::FromGlobalGflags(
    const std::vector<GuestConfig>& guest_configs,
    const ArgsWithAppliedConfig& applied_args) {
  const gflags::CommandLineFlagInfo flag_info =
      gflags::GetCommandLineFlagInfoOrDie(kFlagName);
  FromGflags<int> result = CF_EXPECT(IntFromGlobalGflags(flag_info, kFlagName));
  CF_EXPECT(!result.values.empty());
  CF_EXPECT_EQ(result.values.size(), result.is_default_values.size());

  const int default_or_first = result.values[0];
  const bool first_is_default = result.is_default_values[0];
  if (guest_configs.size() > result.values.size()) {
    const size_t orig_size = result.values.size();
    result.values.resize(guest_configs.size(), default_or_first);
    result.is_default_values.resize(guest_configs.size(), first_is_default);
    if (first_is_default) {
      std::vector<int> default_values;
      for (const absl::string_view part :
           absl::StrSplit(flag_info.default_value, ',')) {
        default_values.push_back(
            CF_EXPECT(ParseInt(std::string(part), kFlagName)));
      }
      if (!default_values.empty()) {
        for (size_t i = orig_size; i < guest_configs.size(); ++i) {
          result.values[i] = default_values[i < default_values.size() ? i : 0];
        }
      }
    }
  }
  for (size_t i = 0; i < guest_configs.size(); ++i) {
    if (result.is_default_values[i] &&
        guest_configs[i].blank_data_image_mb != 0 &&
        !applied_args.HasExplicitPresetFlag(i, kFlagName)) {
      result.values[i] = guest_configs[i].blank_data_image_mb;
    }
  }

  return BlankDataImageMbFlag(std::move(result.values), result.is_default,
                              std::move(result.is_default_values));
}

BlankDataImageMbFlag::BlankDataImageMbFlag(std::vector<int> flag_values,
                                           bool is_default,
                                           std::vector<bool> is_default_values)
    : FlagBase<int>(std::move(flag_values), is_default,
                    std::move(is_default_values)) {}

}  // namespace cuttlefish
