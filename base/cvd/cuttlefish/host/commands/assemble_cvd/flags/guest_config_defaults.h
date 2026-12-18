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

#include <stddef.h>

#include <optional>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"

#include "cuttlefish/host/commands/assemble_cvd/flags/from_gflags.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Expands `result` to `guest_configs.size()` (filling trailing default indices
// from per-index `default_values` when `is_default_values[0]` is true,
// otherwise propagating element 0) and applies `extract_guest_value(guest)` for
// each index where the flag is still at its default and `is_explicit_preset(i)`
// is false.
template <typename T, typename ExtractFn, typename ExplicitPresetFn>
Result<void> ApplyGuestConfigDefaults(
    FromGflags<T>& result, const std::vector<GuestConfig>& guest_configs,
    ExtractFn extract_guest_value, ExplicitPresetFn is_explicit_preset) {
  CF_EXPECT(!result.values.empty());
  CF_EXPECT_EQ(result.values.size(), result.is_default_values.size());

  const T default_or_first = result.values[0];
  const bool first_is_default = result.is_default_values[0];
  if (guest_configs.size() > result.values.size()) {
    const size_t orig_size = result.values.size();
    result.values.resize(guest_configs.size(), default_or_first);
    result.is_default_values.resize(guest_configs.size(), first_is_default);
    if (first_is_default && !result.default_values.empty()) {
      for (size_t i = orig_size; i < guest_configs.size(); ++i) {
        result.values[i] =
            result.default_values[i < result.default_values.size() ? i : 0];
      }
    }
  }
  for (size_t i = 0; i < guest_configs.size(); ++i) {
    const std::optional<T> guest_value = extract_guest_value(guest_configs[i]);
    if (result.is_default_values[i] && guest_value.has_value() &&
        !is_explicit_preset(i)) {
      result.values[i] = *guest_value;
    }
  }
  return {};
}

template <typename T, typename ExtractFn>
Result<void> ApplyGuestConfigDefaults(
    FromGflags<T>& result, const std::vector<GuestConfig>& guest_configs,
    const ArgsWithAppliedConfig& applied_args, absl::string_view flag_name,
    ExtractFn extract_guest_value) {
  return ApplyGuestConfigDefaults(
      result, guest_configs, std::move(extract_guest_value),
      [&applied_args, flag_name](size_t i) {
        return applied_args.HasExplicitPresetFlag(i, flag_name);
      });
}

template <typename T, typename ExtractFn>
Result<void> ApplyGuestConfigDefaults(
    FromGflags<T>& result, const std::vector<GuestConfig>& guest_configs,
    ExtractFn extract_guest_value) {
  return ApplyGuestConfigDefaults(result, guest_configs,
                                  std::move(extract_guest_value),
                                  [](size_t) { return false; });
}

}  // namespace cuttlefish
