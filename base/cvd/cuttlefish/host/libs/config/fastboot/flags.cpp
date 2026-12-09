/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include <ostream>
#include <string>
#include <unordered_set>
#include <vector>

#include "fruit/component.h"
#include "fruit/fruit_forward_decls.h"
#include "fruit/macro.h"

#include "cuttlefish/host/libs/config/config_flag.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_flags.h"
#include "cuttlefish/host/libs/feature/feature.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

class FastbootConfigFlagImpl : public FastbootConfigFlag {
 public:
  INJECT(FastbootConfigFlagImpl(FastbootConfig& config,
                                ConfigFlag& config_flag))
      : config_(config), config_flag_(config_flag) {}

  std::string Name() const override { return "FastbootConfigFlagImpl"; }

  std::unordered_set<FlagFeature*> Dependencies() const override {
    return {static_cast<FlagFeature*>(&config_flag_)};
  }

  Result<void> Process(std::vector<std::string>& args) override {
    config_ = CF_EXPECT(ParseFastbootFlags(args));
    return {};
  }

  bool WriteGflagsCompatHelpXml(std::ostream& out) const override {
    WriteFastbootFlagsHelpXml(config_, out);
    return true;
  }

 private:
  FastbootConfig& config_;
  ConfigFlag& config_flag_;
};

}  // namespace

fruit::Component<fruit::Required<FastbootConfig, ConfigFlag>,
                 FastbootConfigFlag>
FastbootConfigFlagComponent() {
  return fruit::createComponent()
      .bind<FastbootConfigFlag, FastbootConfigFlagImpl>()
      .addMultibinding<FlagFeature, FastbootConfigFlag>();
}

}  // namespace cuttlefish
