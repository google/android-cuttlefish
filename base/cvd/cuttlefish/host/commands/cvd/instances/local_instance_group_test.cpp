//
// Copyright (C) 2022 The Android Open Source Project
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

#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"

#include <string>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/cvd/instances/cvd_persistent_data.pb.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace selector {

static std::string GroupName() { return "yah_ong"; }

class LocalInstanceGroupUnitTest : public testing::Test {
 protected:
  LocalInstanceGroupUnitTest() {}
  Result<LocalInstanceGroup> Get() {
    LocalInstanceGroup::Builder builder(GroupName());
    builder.AddInstance(1, "tv_instance");
    builder.AddInstance(2, "2");
    builder.AddInstance(3, "phone");
    builder.AddInstance(7, "tv_instances");
    return builder.Build();
  }
};

TEST_F(LocalInstanceGroupUnitTest, AddInstancesAndListAll) {
  auto group_res = Get();
  auto instances = group_res->Instances();

  cvd::InstanceGroup group;
  ASSERT_EQ(instances.size(), 4);
}

TEST_F(LocalInstanceGroupUnitTest, SearchById) {
  auto group_res = Get();
  if (!group_res.has_value()) {
    /*
     * Here's why we skip the test rather than see it as a failure.
     *
     * 1. The test is specifically designed for searcy-by-id operations.
     * 2. Adding instance to a group is tested in AddInstances test designed
     *    specifically for it. It's a failure there but not here.
     */
    GTEST_SKIP() << "Failed to add instances to the group.";
  }
  // valid_ids were added in the LocalinstanceGroupUnitTest_SearchById
  // constructor.
  std::vector<unsigned> valid_ids{1, 2, 7};
  std::vector<unsigned> invalid_ids{20, 0, 5};

  // valid search
  for (auto const& valid_id : valid_ids) {
    auto instance_res = group_res->FindInstanceById(valid_id);
    ASSERT_THAT(instance_res, IsOk());
    auto& instance = *instance_res;
    ASSERT_EQ(instance.Id(), valid_id);
  }

  // invalid search
  for (auto const& invalid_id : invalid_ids) {
    auto instance_res = group_res->FindInstanceById(invalid_id);
    // it's okay not to be found
    ASSERT_THAT(instance_res, IsError());
  }
}

TEST_F(LocalInstanceGroupUnitTest,
       BuilderProducesDistinctPureDigitBaseDirBasenamesForPodcvd) {
  Result<LocalInstanceGroup> g1 =
      LocalInstanceGroup::Builder("grp1", "/var/tmp/cvd/0")
          .AddInstance(1)
          .Build();
  Result<LocalInstanceGroup> g2 =
      LocalInstanceGroup::Builder("grp2", "/var/tmp/cvd/0")
          .AddInstance(2)
          .Build();
  ASSERT_THAT(g1, IsOk());
  ASSERT_THAT(g2, IsOk());
  EXPECT_NE(g1->BaseDir(), g2->BaseDir());

  // `podcvd` translates `/var/tmp/cvd/<uid>/<base>` via
  // `/var/tmp/cvd/[0-9]+/[0-9]+`, so the basename must consist strictly of
  // ASCII digits with no underscores or non-numeric suffixes.
  for (const LocalInstanceGroup& grp : {*g1, *g2}) {
    const std::string base = grp.BaseDir();
    const std::string prefix = "/var/tmp/cvd/0/";
    ASSERT_EQ(base.rfind(prefix, 0), 0u);
    const std::string leaf = base.substr(prefix.size());
    ASSERT_FALSE(leaf.empty());
    for (char ch : leaf) {
      EXPECT_GE(ch, '0');
      EXPECT_LE(ch, '9');
    }
  }
}

TEST_F(LocalInstanceGroupUnitTest, CloneProducesIndependentProtoCopy) {
  Result<LocalInstanceGroup> orig =
      LocalInstanceGroup::Builder("clone_grp", "/var/tmp/cvd/0")
          .AddInstance(1)
          .Build();
  ASSERT_THAT(orig, IsOk());
  orig->SetAllStates(cvd::INSTANCE_STATE_RUNNING);

  LocalInstanceGroup copy = orig->Clone();
  orig->SetAllStates(cvd::INSTANCE_STATE_STOPPED);
  EXPECT_EQ(copy.Instances()[0].State(), cvd::INSTANCE_STATE_RUNNING);
}

}  // namespace selector
}  // namespace cuttlefish
