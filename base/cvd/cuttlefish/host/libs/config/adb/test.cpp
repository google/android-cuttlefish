/*
 * Copyright (C) 2021 The Android Open Source Project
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

#include <set>
#include <string>
#include <vector>

#include "gtest/gtest.h"

#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/adb/adb_config_fragment.h"
#include "cuttlefish/host/libs/config/adb/adb_flags.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {

TEST(AdbConfigTest, SetFromFlags) {
  std::vector<std::string> args = {
      "--adb_mode=vsock_tunnel,vsock_half_tunnel,native_vsock,unknown",
      "--run_adb_connector=false",
  };
  const AdbConfig config = CF_ASSERT(ParseAdbFlags(args));
  ASSERT_TRUE(args.empty());

  const std::set<AdbMode> modes = {AdbMode::VsockTunnel,
                                   AdbMode::VsockHalfTunnel,
                                   AdbMode::NativeVsock, AdbMode::Unknown};
  ASSERT_EQ(config.Modes(), modes);
  ASSERT_FALSE(config.RunConnector());
}

TEST(AdbConfigTest, SerializeDeserialize) {
  AdbConfig config1;
  AdbConfigFragment fragment1(config1);
  config1.SetModes({AdbMode::VsockTunnel, AdbMode::VsockHalfTunnel,
                    AdbMode::NativeVsock, AdbMode::Unknown});
  config1.SetRunConnector(false);

  AdbConfig config2;
  AdbConfigFragment fragment2(config2);
  ASSERT_TRUE(fragment2.Deserialize(fragment1.Serialize()));
  ASSERT_EQ(config1.Modes(), config2.Modes());
  ASSERT_EQ(config1.RunConnector(), config2.RunConnector());
}

}  // namespace cuttlefish
