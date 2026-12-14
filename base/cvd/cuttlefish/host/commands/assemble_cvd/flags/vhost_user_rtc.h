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

#include <set>
#include <vector>

#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

/* `--vhost_user_rtc_available_clocks` and `--vhost_user_rtc_alarm` flags */
class VhostUserRtcFlag {
 public:
  struct Options {
    std::set<VhostUserRtcClock> available_clocks;
    bool alarm = false;
  };

  static Result<VhostUserRtcFlag> FromGlobalGflags(const VmManagerFlag&);
  Options ForIndex(size_t index) const;

 private:
  explicit VhostUserRtcFlag(std::vector<Options> values);

  std::vector<Options> values_;
};

}  // namespace cuttlefish
