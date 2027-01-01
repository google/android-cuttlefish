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

#include "cuttlefish/host/commands/cvd/cli/commands/load_configs.h"

#include <cstdint>
#include <limits>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/cvd/cli/parser/load_config.pb.h"
#include "cuttlefish/host/commands/cvd/instances/instance_manager.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using cvd::config::EnvironmentSpecification;
using testing::HasSubstr;

TEST(LoadConfigsTest, LeavesInstanceIdsUnsetForAutomaticAllocation) {
  EnvironmentSpecification env_spec;
  env_spec.mutable_common()->set_group_name("group");
  env_spec.add_instances()->set_name("first");
  env_spec.add_instances()->set_name("second");

  InstanceGroupParams params =
      CF_ASSERT(BuildLoadConfigInstanceGroupParams(env_spec));

  EXPECT_EQ(params.group_name, "group");
  ASSERT_EQ(params.instances.size(), 2);
  EXPECT_FALSE(params.instances[0].instance_id.has_value());
  EXPECT_FALSE(params.instances[1].instance_id.has_value());
  EXPECT_EQ(params.instances[0].per_instance_name, "first");
  EXPECT_EQ(params.instances[1].per_instance_name, "second");
}

TEST(LoadConfigsTest, AssignsSequentialInstanceIdsFromBase) {
  EnvironmentSpecification env_spec;
  env_spec.mutable_common()->set_base_instance_num(11);
  env_spec.add_instances()->set_name("first");
  env_spec.add_instances()->set_name("second");
  env_spec.add_instances()->set_name("third");

  InstanceGroupParams params =
      CF_ASSERT(BuildLoadConfigInstanceGroupParams(env_spec));

  ASSERT_EQ(params.instances.size(), 3);
  EXPECT_EQ(params.instances[0].instance_id, 11);
  EXPECT_EQ(params.instances[1].instance_id, 12);
  EXPECT_EQ(params.instances[2].instance_id, 13);
}

TEST(LoadConfigsTest, RejectsZeroBaseInstanceNum) {
  EnvironmentSpecification env_spec;
  env_spec.mutable_common()->set_base_instance_num(0);
  env_spec.add_instances();

  EXPECT_THAT(BuildLoadConfigInstanceGroupParams(env_spec),
              IsErrorAndMessage(
                  HasSubstr("base_instance_num must be greater than zero")));
}

TEST(LoadConfigsTest, RejectsInstanceIdOverflow) {
  EnvironmentSpecification env_spec;
  env_spec.mutable_common()->set_base_instance_num(
      std::numeric_limits<uint32_t>::max());
  env_spec.add_instances();
  env_spec.add_instances();

  EXPECT_THAT(BuildLoadConfigInstanceGroupParams(env_spec),
              IsErrorAndMessage(HasSubstr("exceeds the maximum instance id")));
}

}  // namespace
}  // namespace cuttlefish
