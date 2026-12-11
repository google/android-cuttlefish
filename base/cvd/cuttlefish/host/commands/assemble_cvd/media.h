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

#pragma once

#include <string>
#include <vector>

#include "json/value.h"

#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

class MediaConfigsFragment : public ConfigFragment {
 public:
  explicit MediaConfigsFragment(
      std::vector<std::vector<CuttlefishConfig::MediaConfig>> configs);

  std::string Name() const override;
  Json::Value Serialize() const override;
  bool Deserialize(const Json::Value& json) override;

 private:
  static constexpr char kMediaConfigs[] = "media_configs";
  static constexpr char kType[] = "type";
  static constexpr char kLensFacing[] = "lens_facing";

  std::vector<std::vector<CuttlefishConfig::MediaConfig>> configs_;
};

}  // namespace cuttlefish
