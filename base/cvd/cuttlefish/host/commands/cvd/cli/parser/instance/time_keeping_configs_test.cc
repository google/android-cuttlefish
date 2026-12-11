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

#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/commands/cvd/cli/parser/test_common.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using testing::Not;

TEST(TimeKeepingFlagsParserTest, EmptyAndAllDisabledEmitNoFlags) {
  std::string test_string = R""""(
{
    "instances": [
        {},
        {
            "time_keeping": {
                "available_clocks": {
                    "host_utc": false,
                    "host_tai": false,
                    "host_monotonic": false
                },
                "alarm": false
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  const std::vector<std::string> serialized_data =
      CF_ASSERT(LaunchCvdParserTester(json_configs));
  EXPECT_FALSE(
      FindConfig(serialized_data, R"(--vhost_user_rtc_available_clocks=)"));
  EXPECT_FALSE(FindConfig(serialized_data, R"(--vhost_user_rtc_alarm=)"));
}

TEST(TimeKeepingFlagsParserTest, AlarmWithoutClocksFails) {
  std::string test_string = R""""(
{
    "instances": [
        {
            "time_keeping": {
                "alarm": true
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  EXPECT_THAT(LaunchCvdParserTester(json_configs), Not(IsOk()));
}

TEST(TimeKeepingFlagsParserTest, AlarmWithExplicitlyDisabledClocksFails) {
  std::string test_string = R""""(
{
    "instances": [
        {
            "time_keeping": {
                "available_clocks": {
                    "host_utc": false,
                    "host_tai": false,
                    "host_monotonic": false
                },
                "alarm": true
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  EXPECT_THAT(LaunchCvdParserTester(json_configs), Not(IsOk()));
}

TEST(TimeKeepingFlagsParserTest, TwoInstancesPartialClocksAndAlarm) {
  std::string test_string = R""""(
{
    "instances": [
        {
            "time_keeping": {
                "available_clocks": {
                    "host_utc": true,
                    "host_monotonic": true
                },
                "alarm": true
            }
        },
        {
            "time_keeping": {
                "available_clocks": {
                    "host_tai": true
                }
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  const std::vector<std::string> serialized_data =
      CF_ASSERT(LaunchCvdParserTester(json_configs));
  EXPECT_TRUE(FindConfig(
      serialized_data,
      R"(--vhost_user_rtc_available_clocks=host_utc:host_monotonic,host_tai)"));
  EXPECT_TRUE(
      FindConfig(serialized_data, R"(--vhost_user_rtc_alarm=true,false)"));
}

TEST(TimeKeepingFlagsParserTest, FirstInstanceDisabledSecondEnabled) {
  std::string test_string = R""""(
{
    "instances": [
        {},
        {
            "time_keeping": {
                "available_clocks": {
                    "host_utc": true
                }
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  const std::vector<std::string> serialized_data =
      CF_ASSERT(LaunchCvdParserTester(json_configs));
  EXPECT_TRUE(FindConfig(serialized_data,
                         R"(--vhost_user_rtc_available_clocks=,host_utc)"));
  EXPECT_FALSE(FindConfig(serialized_data, R"(--vhost_user_rtc_alarm=)"));
}

TEST(TimeKeepingFlagsParserTest, SingleClockOmitsAlarmFlag) {
  std::string test_string = R""""(
{
    "instances": [
        {
            "time_keeping": {
                "available_clocks": {
                    "host_tai": true
                }
            }
        }
    ]
}
  )"""";

  Json::Value json_configs;
  ASSERT_TRUE(ParseJsonString(test_string, json_configs));
  const std::vector<std::string> serialized_data =
      CF_ASSERT(LaunchCvdParserTester(json_configs));
  EXPECT_TRUE(FindConfig(serialized_data,
                         R"(--vhost_user_rtc_available_clocks=host_tai)"));
  EXPECT_FALSE(FindConfig(serialized_data, R"(--vhost_user_rtc_alarm=)"));
}

}  // namespace
}  // namespace cuttlefish
