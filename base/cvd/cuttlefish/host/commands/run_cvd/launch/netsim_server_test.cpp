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

#include "cuttlefish/host/commands/run_cvd/launch/netsim_server.h"

#include <utility>

#include "gtest/gtest.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {
namespace {

CuttlefishConfig PrimaryNetsimNfcConfig() {
  CuttlefishConfig config;
  config.set_enable_host_nfc(true);
  config.set_enable_host_nfc_connector(false);
  config.set_netsim_instance_num(0);
  config.set_netsim_connector_instance_num(0);
  config.ForInstance(1).set_start_casimir(false);
  return config;
}

TEST(NetsimServerTest, ShouldPassCasimirRfPathDisabledWhenNfcDisabled) {
  CuttlefishConfig config = PrimaryNetsimNfcConfig();
  config.set_enable_host_nfc(false);
  EXPECT_FALSE(
      ShouldPassCasimirRfPath(config, std::as_const(config).ForInstance(1)));

  config.set_enable_host_nfc(true);
  config.set_enable_host_nfc_connector(true);
  EXPECT_FALSE(
      ShouldPassCasimirRfPath(config, std::as_const(config).ForInstance(1)));
}

TEST(NetsimServerTest, ShouldPassCasimirRfPathEnabledForPrimaryNetsimNfc) {
  const CuttlefishConfig config = PrimaryNetsimNfcConfig();
  EXPECT_TRUE(ShouldPassCasimirRfPath(config, config.ForInstance(1)));
}

TEST(NetsimServerTest,
     ShouldPassCasimirRfPathDisabledWhenStandaloneCasimirRuns) {
  CuttlefishConfig config = PrimaryNetsimNfcConfig();
  config.ForInstance(1).set_start_casimir(true);
  EXPECT_FALSE(
      ShouldPassCasimirRfPath(config, std::as_const(config).ForInstance(1)));
}

TEST(NetsimServerTest, ShouldPassCasimirRfPathDisabledInConnectorMode) {
  CuttlefishConfig config = PrimaryNetsimNfcConfig();
  config.set_netsim_instance_num(1);
  config.set_netsim_connector_instance_num(0);
  EXPECT_FALSE(
      ShouldPassCasimirRfPath(config, std::as_const(config).ForInstance(1)));
}

}  // namespace
}  // namespace cuttlefish
