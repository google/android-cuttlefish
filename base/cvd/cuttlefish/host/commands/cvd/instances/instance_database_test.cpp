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

#include "cuttlefish/host/commands/cvd/instances/instance_database.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/commands/cvd/instances/cvd_persistent_data.pb.h"
#include "cuttlefish/host/commands/cvd/instances/instance_database_helper.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

/*
 * SetUp creates a mock ANDROID_HOST_OUT directory where there is
 * bin/launch_cvd, and a "Workspace" directory where supposedly HOME
 * directories for each LocalInstanceGroup will be populated.
 *
 * InstanceDatabase APIs conduct validity checks: e.g. if the host tool
 * directory actually has host tools such as launch_cvd, if the "HOME"
 * directory for the LocalInstanceGroup is actually an existing directory,
 * and so on.
 *
 * With TEST_F(Suite, Test), the following is the class declaration:
 *  class Suite : public testing::Test;
 *  class Suite_Test : public Suite;
 *
 * Thus, the set up is done inside the constructor of the Suite base class.
 * Also, cleaning up the directories and files are done inside the destructor.
 * If creating files/directories fails, the "Test" is skipped.
 *
 */

namespace cuttlefish {
namespace selector {

LocalInstanceGroup::Builder GroupParamWithInstances(
    const std::string& name, const std::string& home_dir,
    const std::string& host_path,
    const std::vector<std::optional<std::string>>& product_paths,
    const std::vector<std::pair<unsigned, std::string>>& instances) {
  LocalInstanceGroup::Builder builder(name);
  for (const auto& pair : instances) {
    builder.AddInstance(pair.first, pair.second);
  }
  return builder;
}

TEST_F(CvdInstanceDatabaseTest, Empty) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  ASSERT_THAT(db.IsEmpty(), IsOkAndValue(true));
  auto group_res = db.InstanceGroups();
  ASSERT_TRUE(group_res.has_value() && (*group_res).empty());
}

TEST_F(CvdInstanceDatabaseTest, AddWithInvalidGroupInfo) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  // populate home directories under Workspace()
  const std::string home{Workspace() + "/" + "meow"};
  if (!EnsureDirectoryExists(home).has_value()) {
    // if ever failed, skip
    GTEST_SKIP() << "Failed to find/create " << home;
  }
  const std::string invalid_host_artifacts_path{Workspace() + "/" + "host_out"};
  if (!EnsureDirectoryExists(invalid_host_artifacts_path).has_value() ||
      !EnsureDirectoryExists(invalid_host_artifacts_path + "/bin")
           .has_value()) {
    GTEST_SKIP() << "Failed to find/create "
                 << invalid_host_artifacts_path + "/bin";
  }

  auto group_builder1 =
      GroupParamWithInstances("0invalid_group_name", home, HostArtifactsPath(),
                              {HostArtifactsPath()}, {{2, "name"}});
  auto result_bad_group_name =
      db.AddInstanceGroup(group_builder1.Build().value());

  // Everything is correct but one thing: the host artifacts directory does not
  // have host tool files such as launch_cvd
  auto group_builder2 =
      GroupParamWithInstances("0invalid_group_name", home, HostArtifactsPath(),
                              {HostArtifactsPath()}, {{2, "name"}});
  auto result_non_qualifying_host_tool_dir =
      db.AddInstanceGroup(group_builder2.Build().value());

  ASSERT_FALSE(result_bad_group_name.has_value());
  ASSERT_FALSE(result_non_qualifying_host_tool_dir.has_value());
}

TEST_F(CvdInstanceDatabaseTest, AddWithValidGroupInfo) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  const std::string home0{Workspace() + "/" + "home0"};
  if (!EnsureDirectoryExists(home0).has_value()) {
    GTEST_SKIP() << "Failed to find/create " << home0;
  }
  const std::string home1{Workspace() + "/" + "home1"};
  if (!EnsureDirectoryExists(home1).has_value()) {
    GTEST_SKIP() << "Failed to find/create " << home1;
  }

  auto group_builder1 = GroupParamWithInstances(
      "meow", home0, HostArtifactsPath(), {HostArtifactsPath()}, {{1, "name"}});
  ASSERT_TRUE(db.AddInstanceGroup(group_builder1.Build().value()).has_value());

  auto group_builder2 =
      GroupParamWithInstances("miaou", home1, HostArtifactsPath(),
                              {HostArtifactsPath()}, {{2, "name"}});
  ASSERT_TRUE(db.AddInstanceGroup(group_builder2.Build().value()).has_value());
}

TEST_F(CvdInstanceDatabaseTest, AddToTakenHome) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  const std::string home{Workspace() + "/" + "my_home"};
  if (!EnsureDirectoryExists(home).has_value()) {
    GTEST_SKIP() << "Failed to find/create " << home;
  }

  auto group_builder1 = GroupParamWithInstances(
      "meow", home, HostArtifactsPath(), {HostArtifactsPath()}, {{1, "name"}});
  ASSERT_TRUE(db.AddInstanceGroup(group_builder1.Build().value()).has_value());
  auto group_builder2 = GroupParamWithInstances(
      "meow", home, HostArtifactsPath(), {HostArtifactsPath()}, {{2, "name"}});
  ASSERT_FALSE(db.AddInstanceGroup(group_builder2.Build().value()).has_value());
}

TEST_F(CvdInstanceDatabaseTest, Clear) {
  /* AddGroups(name):
   *   HOME: Workspace() + "/" + name
   *   HostArtifactsPath: Workspace() + "/" + "android_host_out"
   *   group_ := LocalInstanceGroup(name, HOME, HostArtifactsPath)
   */
  if (!SetUpOk() || !AddGroup("nyah", {{1, "name"}}) ||
      !AddGroup("yah_ong", {{2, "name"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();

  // test Clear()
  ASSERT_THAT(db.IsEmpty(), IsOkAndValue(false));
  ASSERT_TRUE(db.Clear().has_value());
  ASSERT_THAT(db.IsEmpty(), IsOkAndValue(true));
}

TEST_F(CvdInstanceDatabaseTest, SearchGroups) {
  if (!SetUpOk() || !AddGroup("myau", {{1, "name"}}) ||
      !AddGroup("miau", {{2, "name"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  const std::string valid_group_name{"myau"};
  const std::string invalid_group_name{"nosuchgroup"};

  auto valid_groups = db.FindGroups({.group_name = valid_group_name});
  auto valid_group = db.FindGroup({.group_name = valid_group_name});
  auto invalid_groups = db.FindGroups({.group_name = invalid_group_name});
  auto invalid_group = db.FindGroup({.group_name = invalid_group_name});

  ASSERT_TRUE(valid_groups.has_value());
  ASSERT_EQ(valid_groups->size(), 1);
  ASSERT_TRUE(valid_group.has_value());

  ASSERT_TRUE(invalid_groups.has_value());
  ASSERT_EQ(invalid_groups->size(), 0);
  ASSERT_FALSE(invalid_group.has_value());
}

TEST_F(CvdInstanceDatabaseTest, RemoveGroup) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  if (!AddGroup("miaaaw", {{1, "name"}}) || !AddGroup("meow", {{2, "name"}}) ||
      !AddGroup("mjau", {{3, "name"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto eng_group = db.FindGroup({.group_name = "meow"});
  if (!eng_group.has_value()) {
    GTEST_SKIP() << "meow"
                 << " group was not found.";
  }

  ASSERT_THAT(db.RemoveInstanceGroup(eng_group->GroupName()),
              IsOkAndValue(true));
  ASSERT_THAT(db.RemoveInstanceGroup(eng_group->GroupName()),
              IsOkAndValue(false));
}

TEST_F(CvdInstanceDatabaseTest, AddInstances) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  ASSERT_TRUE(AddGroup({"yah_ong1"}, {{1, "yumi"}, {2, "tiger"}}));
  ASSERT_FALSE(AddGroup({"yah_ong2"}, {{3, "yumi"}, {4, "yumi"}}));
  ASSERT_FALSE(AddGroup({"yah_ong3"}, {{5, "yumi"}, {5, "tiger"}}));
  ASSERT_FALSE(AddGroup({"yah_ong4"}, {{1, "yumi"}, {6, "tiger"}}));
  auto kitty_group = db.FindGroup({.group_name = "yah_ong1"});
  if (!kitty_group.has_value()) {
    GTEST_SKIP() << "yah_ong1"
                 << " group was not found";
  }
  const auto& instances = kitty_group->Instances();
  for (auto const& instance : instances) {
    ASSERT_TRUE(instance.Name() == "yumi" || instance.Name() == "tiger");
  }
}

TEST_F(CvdInstanceDatabaseTest, AddInstancesInvalid) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  ASSERT_FALSE(AddGroup("yah_ong", {{1, "!yumi"}}));
  ASSERT_FALSE(AddGroup("yah_ong2", {{2, "ti ger"}}));
}

TEST_F(CvdInstanceDatabaseTest, FindByInstanceId) {
  // The start of set up
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("miau", {{1, "8"}, {10, "tv-instance"}})) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("nyah",
                {{7, "my_favorite_phone"}, {11, "tv-instance"}, {3, "3_"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  auto miau_group = db.FindGroup({.group_name = "miau"});
  auto nyah_group = db.FindGroup({.group_name = "nyah"});
  if (!miau_group.has_value() || !nyah_group.has_value()) {
    GTEST_SKIP() << "miau or nyah group"
                 << " group was not found";
  }
  // The end of set up

  auto result1 = db.FindInstanceWithGroup({.instance_id = 1});
  auto result10 = db.FindInstanceWithGroup({.instance_id = 10});
  auto result7 = db.FindInstanceWithGroup({.instance_id = 7});
  auto result11 = db.FindInstanceWithGroup({.instance_id = 11});
  auto result3 = db.FindInstanceWithGroup({.instance_id = 3});
  auto result_invalid = db.FindInstanceWithGroup({.instance_id = 20});

  ASSERT_TRUE(result1.has_value());
  ASSERT_TRUE(result10.has_value());
  ASSERT_TRUE(result7.has_value());
  ASSERT_TRUE(result11.has_value());
  ASSERT_TRUE(result3.has_value());
  ASSERT_EQ(result1->first.Name(), "8");
  ASSERT_EQ(result10->first.Name(), "tv-instance");
  ASSERT_EQ(result7->first.Name(), "my_favorite_phone");
  ASSERT_EQ(result11->first.Name(), "tv-instance");
  ASSERT_EQ(result3->first.Name(), "3_");
  ASSERT_FALSE(result_invalid.has_value());
}

TEST_F(CvdInstanceDatabaseTest, FindByPerInstanceName) {
  // starting set up
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("miau", {{1, "8"}, {10, "tv_instance"}})) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("nyah", {{7, "my_favorite_phone"}, {11, "tv_instance"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  auto miau_group = db.FindGroup({.group_name = "miau"});
  auto nyah_group = db.FindGroup({.group_name = "nyah"});
  if (!miau_group.has_value() || !nyah_group.has_value()) {
    GTEST_SKIP() << "miau or nyah "
                 << " group was not found";
  }
  // end of set up

  auto result1 = db.FindInstanceWithGroup({.instance_names = {"8"}});
  auto result7 =
      db.FindInstanceWithGroup({.instance_names = {"my_favorite_phone"}});
  auto result_invalid =
      db.FindInstanceWithGroup({.instance_names = {"name_never_seen"}});

  ASSERT_TRUE(result1.has_value());
  ASSERT_TRUE(result7.has_value());
  ASSERT_EQ(result1->first.Id(), 1);
  ASSERT_EQ(result7->first.Id(), 7);
  ASSERT_FALSE(result_invalid.has_value());
}

TEST_F(CvdInstanceDatabaseTest, FindGroupByPerInstanceName) {
  // starting set up
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("miau", {{1, "8"}, {10, "tv_instance"}})) {
    GTEST_SKIP() << Error().msg;
  }
  if (!AddGroup("nyah", {{7, "my_favorite_phone"}, {11, "tv_instance"}})) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();
  auto miau_group = db.FindGroup({.group_name = "miau"});
  auto nyah_group = db.FindGroup({.group_name = "nyah"});
  if (!miau_group.has_value() || !nyah_group.has_value()) {
    GTEST_SKIP() << "miau or nyah "
                 << " group was not found";
  }
  // end of set up

  auto result_miau = db.FindGroups({.instance_names = {"8"}});
  auto result_both = db.FindGroups({.instance_names = {"tv_instance"}});
  auto result_nyah = db.FindGroups({.instance_names = {"my_favorite_phone"}});
  auto result_invalid = db.FindGroups({.instance_names = {"name_never_seen"}});

  ASSERT_TRUE(result_miau.has_value());
  ASSERT_TRUE(result_both.has_value());
  ASSERT_TRUE(result_nyah.has_value());
  ASSERT_TRUE(result_invalid.has_value());
  ASSERT_EQ(result_miau->size(), 1);
  ASSERT_EQ(result_both->size(), 2);
  ASSERT_EQ(result_nyah->size(), 1);
  ASSERT_TRUE(result_invalid->empty())
      << "result_invalid should be empty but with size: "
      << result_invalid->size();
}

TEST_F(CvdInstanceDatabaseTest, AddInstancesTogether) {
  // starting set up
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();

  ASSERT_TRUE(AddGroup("miau", {{1, "8"}, {10, "tv_instance"}}));

  auto result_8 = db.FindInstanceWithGroup({.instance_names = {"8"}});
  auto result_tv =
      db.FindInstanceWithGroup({.instance_names = {"tv_instance"}});

  ASSERT_THAT(result_8, IsOk());
  ASSERT_THAT(result_tv, IsOk());
}

TEST_F(CvdInstanceDatabaseTest, UpdateInstances) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();

  LocalInstanceGroup::Builder builder("grp1");
  builder.AddInstance(1, "ins1");
  builder.AddInstance(2, "ins2");

  Result<LocalInstanceGroup> group_res = builder.Build();
  ASSERT_THAT(group_res, IsOk());
  auto add_res = db.AddInstanceGroup(*group_res);
  ASSERT_TRUE(add_res.has_value())
      << "Failed to add group to db: " << add_res.error().Message();

  auto instance_group = *(std::move(group_res));
  auto& instance1 = instance_group.Instances()[0];
  instance1.SetState(cvd::INSTANCE_STATE_STARTING);
  auto& instance2 = instance_group.Instances()[1];
  instance2.SetState(cvd::INSTANCE_STATE_STARTING);

  auto update_res = db.UpdateInstanceGroup(instance_group);
  ASSERT_TRUE(update_res.has_value())
      << "Failed to update database: " << update_res.error().Message();

  auto find_res = db.FindGroup({.group_name = "grp1"});
  ASSERT_TRUE(find_res.has_value()) << find_res.error().Message();

  EXPECT_EQ(find_res->Instances()[0].Id(), 1);
  EXPECT_EQ(find_res->Instances()[1].Id(), 2);
  EXPECT_EQ(find_res->Instances()[0].State(), cvd::INSTANCE_STATE_STARTING);
  EXPECT_EQ(find_res->Instances()[1].State(), cvd::INSTANCE_STATE_STARTING);
}

TEST_F(CvdInstanceDatabaseTest, CompareAndUpdateInstanceStatesUsesSnapshotCas) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();

  Result<LocalInstanceGroup> grp_res =
      LocalInstanceGroup::Builder("cas_grp").AddInstance(1, "ins1").Build();
  ASSERT_THAT(grp_res, IsOk());
  ASSERT_THAT(db.AddInstanceGroup(*grp_res), IsOk());

  Result<LocalInstanceGroup> stale_snapshot =
      db.FindGroup({.group_name = "cas_grp"});
  ASSERT_THAT(stale_snapshot, IsOk());

  // Advance state in DB to RUNNING via an independent lookup
  // (`LocalInstanceGroup` shares `group_proto_` across shallow copies), then
  // verify CAS against the stale PREPARING snapshot is a no-op while CAS
  // against RUNNING succeeds.
  Result<LocalInstanceGroup> running = db.FindGroup({.group_name = "cas_grp"});
  ASSERT_THAT(running, IsOk());
  running->SetAllStates(cvd::INSTANCE_STATE_RUNNING);
  ASSERT_THAT(db.UpdateInstanceGroup(*running), IsOk());

  ASSERT_THAT(db.CompareAndUpdateInstanceStates(
                  *stale_snapshot, {{1, cvd::INSTANCE_STATE_STOPPED}}),
              IsOkAndValue(false));
  ASSERT_THAT(db.CompareAndUpdateInstanceStates(
                  *running, {{1, cvd::INSTANCE_STATE_STOPPED}}),
              IsOkAndValue(true));

  Result<LocalInstanceGroup> final_grp =
      db.FindGroup({.group_name = "cas_grp"});
  ASSERT_THAT(final_grp, IsOk());
  EXPECT_EQ(final_grp->Instances()[0].State(), cvd::INSTANCE_STATE_STOPPED);

  // Removing and recreating the group under the same name with a different
  // base/home directory must reject updates from the pre-recreation snapshot.
  ASSERT_THAT(db.RemoveInstanceGroup("cas_grp"), IsOkAndValue(true));
  Result<LocalInstanceGroup> recreated =
      LocalInstanceGroup::Builder("cas_grp", Workspace() + "/recreated")
          .AddInstance(1, "ins1")
          .Build();
  ASSERT_THAT(recreated, IsOk());
  recreated->SetAllStates(cvd::INSTANCE_STATE_STOPPED);
  ASSERT_THAT(db.AddInstanceGroup(*recreated), IsOk());
  EXPECT_THAT(db.CompareAndUpdateInstanceStates(
                  *final_grp, {{1, cvd::INSTANCE_STATE_RUNNING}}),
              IsOkAndValue(false));
}

TEST_F(CvdInstanceDatabaseTest,
       CompareAndUpdateInstanceStatesChecksOnlyUpdatedInstances) {
  if (!SetUpOk()) {
    GTEST_SKIP() << Error().msg;
  }
  auto& db = GetDb();

  LocalInstanceGroup grp = CF_ASSERT(LocalInstanceGroup::Builder("multi_cas")
                                         .AddInstance(1, "ins1")
                                         .AddInstance(2, "ins2")
                                         .Build());
  grp.SetAllStates(cvd::INSTANCE_STATE_RUNNING);
  ASSERT_THAT(db.AddInstanceGroup(grp), IsOk());

  LocalInstanceGroup snapshot = grp.Clone();
  ASSERT_THAT(db.CompareAndUpdateInstanceStates(
                  snapshot, {{1, cvd::INSTANCE_STATE_STOPPED}}),
              IsOkAndValue(true));
  // Updating instance 2 against the earlier snapshot still succeeds because
  // instance 2's expected state (`RUNNING`) matches even though instance 1
  // changed to `STOPPED`.
  ASSERT_THAT(db.CompareAndUpdateInstanceStates(
                  snapshot, {{2, cvd::INSTANCE_STATE_UNREACHABLE}}),
              IsOkAndValue(true));

  LocalInstanceGroup stored =
      CF_ASSERT(db.FindGroup({.group_name = "multi_cas"}));
  EXPECT_EQ(stored.Instances()[0].State(), cvd::INSTANCE_STATE_STOPPED);
  EXPECT_EQ(stored.Instances()[1].State(), cvd::INSTANCE_STATE_UNREACHABLE);
}

}  // namespace selector
}  // namespace cuttlefish
