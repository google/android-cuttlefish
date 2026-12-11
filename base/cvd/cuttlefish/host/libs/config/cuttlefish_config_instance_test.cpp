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

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <fstream>
#include <set>
#include <string>
#include <utility>

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

TEST(CuttlefishConfigInstanceTest, FrameRepeatIntervalDefaultsWhenUnset) {
  // A config written before the setting existed has no key for it.
  CuttlefishConfig config;
  EXPECT_GT(
      std::as_const(config).ForInstance(1).webrtc_frame_repeat_interval_ms(),
      0);
}

TEST(CuttlefishConfigInstanceTest, FrameRepeatIntervalSurvivesSaveAndLoad) {
  CuttlefishConfig config;
  config.ForInstance(1).set_webrtc_frame_repeat_interval_ms(500);

  const std::string path =
      ::testing::TempDir() + "/frame_repeat_interval_config.json";
  ASSERT_TRUE(config.SaveToFile(path));

  CuttlefishConfig loaded;
  ASSERT_TRUE(loaded.LoadFromFile(path.c_str()));
  EXPECT_EQ(
      std::as_const(loaded).ForInstance(1).webrtc_frame_repeat_interval_ms(),
      500);
}

TEST(CuttlefishConfigInstanceTest, VhostUserRtcDefaultsWhenUnset) {
  CuttlefishConfig config;
  const CuttlefishConfig::InstanceSpecific instance =
      std::as_const(config).ForInstance(1);
  EXPECT_FALSE(instance.vhost_user_rtc());
  EXPECT_FALSE(instance.vhost_user_rtc_alarm());
  const std::set<VhostUserRtcClock> clocks =
      CF_ASSERT(instance.vhost_user_rtc_available_clocks());
  EXPECT_TRUE(clocks.empty());
}

TEST(CuttlefishConfigInstanceTest, VhostUserRtcSurvivesSaveAndLoad) {
  const std::set<VhostUserRtcClock> expected_clocks = {
      VhostUserRtcClock::kHostUtc,
      VhostUserRtcClock::kHostMonotonic,
  };
  CuttlefishConfig config;
  config.ForInstance(1).set_vhost_user_rtc_available_clocks(expected_clocks);
  config.ForInstance(1).set_vhost_user_rtc_alarm(true);

  const std::string path = ::testing::TempDir() + "/vhost_user_rtc_config.json";
  ASSERT_TRUE(config.SaveToFile(path));

  CuttlefishConfig loaded;
  ASSERT_TRUE(loaded.LoadFromFile(path.c_str()));
  const CuttlefishConfig::InstanceSpecific instance =
      std::as_const(loaded).ForInstance(1);
  EXPECT_TRUE(instance.vhost_user_rtc());
  EXPECT_TRUE(instance.vhost_user_rtc_alarm());
  const std::set<VhostUserRtcClock> clocks =
      CF_ASSERT(instance.vhost_user_rtc_available_clocks());
  EXPECT_EQ(clocks, expected_clocks);
}

TEST(CuttlefishConfigInstanceTest, VhostUserRtcRejectsNonArrayJson) {
  const std::string path =
      ::testing::TempDir() + "/vhost_user_rtc_invalid_config.json";
  {
    std::ofstream out(path);
    ASSERT_TRUE(out.is_open());
    out << R"({"instances":{"1":{"vhost_user_rtc_available_clocks":"host_utc"}}})";
  }

  CuttlefishConfig loaded;
  ASSERT_TRUE(loaded.LoadFromFile(path.c_str()));
  const CuttlefishConfig::InstanceSpecific instance =
      std::as_const(loaded).ForInstance(1);
  EXPECT_FALSE(instance.vhost_user_rtc());
  EXPECT_THAT(instance.vhost_user_rtc_available_clocks(), testing::Not(IsOk()));
}

}  // namespace
}  // namespace cuttlefish
