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
#pragma once

#include <set>
#include <string>

#include "absl/strings/string_view.h"

namespace cuttlefish {

enum class AdbMode {
  VsockTunnel,
  VsockHalfTunnel,
  NativeVsock,
  Tcp,
  Unknown,
};

AdbMode StringToAdbMode(absl::string_view mode);
std::string AdbModeToString(AdbMode mode);

class AdbConfig {
 public:
  const std::set<AdbMode>& Modes() const;
  void SetModes(const std::set<AdbMode>&);
  void SetModes(std::set<AdbMode>&&);

  bool RunConnector() const;
  void SetRunConnector(bool);

 private:
  std::set<AdbMode> modes_;
  bool run_connector_ = false;
};

}  // namespace cuttlefish
