/*
 * Copyright (C) 2018 The Android Open Source Project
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
#include "cuttlefish/host/libs/config/adb/adb_config.h"

#include <set>
#include <utility>

namespace cuttlefish {

const std::set<AdbMode>& AdbConfig::Modes() const { return modes_; }

void AdbConfig::SetModes(const std::set<AdbMode>& modes) { modes_ = modes; }

void AdbConfig::SetModes(std::set<AdbMode>&& modes) {
  modes_ = std::move(modes);
}

bool AdbConfig::RunConnector() const { return run_connector_; }

void AdbConfig::SetRunConnector(bool run) { run_connector_ = run; }

}  // namespace cuttlefish
