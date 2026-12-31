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

#include <string>
#include <vector>

#include "cuttlefish/host/commands/assemble_cvd/flags/flag_base.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

class AmbientComputeServerBinaryFlag : public FlagBase<std::string> {
 public:
  static Result<AmbientComputeServerBinaryFlag> FromGlobalGflags(
      const std::vector<GuestConfig>& guest_configs,
      const ArgsWithAppliedConfig& applied_args);
  ~AmbientComputeServerBinaryFlag() override = default;

  // Resolves relative paths against DefaultHostArtifactsPath and validates
  // the path for `index`. Returns "" if disabled, or logs a warning and
  // returns "" when a missing binary came from guest config defaults rather
  // than an explicit CLI flag.
  Result<std::string> ResolvedForIndex(size_t index) const;

 private:
  explicit AmbientComputeServerBinaryFlag(std::vector<std::string> flag_values,
                                          bool is_default,
                                          std::vector<bool> is_default_values);
};

}  // namespace cuttlefish
