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

#include "cuttlefish/host/libs/config/data_image.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/data_image_policy.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

namespace fs = std::filesystem;

class DataImageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    temp_dir_ = fs::path(::testing::TempDir()) /
                (std::string(info->test_suite_name()) + "_" + info->name());
    fs::remove_all(temp_dir_);
    fs::create_directories(temp_dir_);
  }

  void TearDown() override { fs::remove_all(temp_dir_); }

  fs::path temp_dir_;
};

TEST_F(DataImageTest, CreatesBlankImageWhenAlwaysCreateAndMissing) {
  const fs::path build_img = temp_dir_ / "build_userdata.img";
  const fs::path instance_img = temp_dir_ / "userdata.img";

  CuttlefishConfig config;
  auto instance = config.ForInstance(1);
  instance.set_data_policy(DataImagePolicy::AlwaysCreate);
  instance.set_data_image(build_img.string());
  instance.set_new_data_image(instance_img.string());
  instance.set_blank_data_image_mb(2);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  ASSERT_TRUE(fs::exists(instance_img));
  EXPECT_EQ(fs::file_size(instance_img), uint64_t{2} << 20);
}

TEST_F(DataImageTest, PreservesExistingNewDataImageWhenAlwaysCreate) {
  const fs::path build_img = temp_dir_ / "build_userdata.img";
  const fs::path instance_img = temp_dir_ / "userdata.img";

  CuttlefishConfig config;
  auto instance = config.ForInstance(1);
  instance.set_data_policy(DataImagePolicy::AlwaysCreate);
  instance.set_data_image(build_img.string());
  instance.set_new_data_image(instance_img.string());
  instance.set_blank_data_image_mb(2);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  const auto past_time =
      fs::last_write_time(instance_img) - std::chrono::minutes(5);
  fs::last_write_time(instance_img, past_time);
  struct stat before_stat{};
  ASSERT_EQ(stat(instance_img.c_str(), &before_stat), 0);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  struct stat after_stat{};
  ASSERT_EQ(stat(instance_img.c_str(), &after_stat), 0);
  EXPECT_EQ(after_stat.st_ino, before_stat.st_ino);
  EXPECT_EQ(after_stat.st_size, before_stat.st_size);
  EXPECT_EQ(fs::last_write_time(instance_img), past_time);
}

TEST_F(DataImageTest, PreservesExistingNewDataImageWhenBuildImageMissing) {
  const fs::path missing_build_img = temp_dir_ / "missing_userdata.img";
  const fs::path instance_img = temp_dir_ / "userdata.img";

  CuttlefishConfig config;
  auto instance = config.ForInstance(1);
  instance.set_data_policy(DataImagePolicy::UseExisting);
  instance.set_data_image(missing_build_img.string());
  instance.set_new_data_image(instance_img.string());
  instance.set_blank_data_image_mb(2);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  const auto past_time =
      fs::last_write_time(instance_img) - std::chrono::minutes(5);
  fs::last_write_time(instance_img, past_time);
  struct stat before_stat{};
  ASSERT_EQ(stat(instance_img.c_str(), &before_stat), 0);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  struct stat after_stat{};
  ASSERT_EQ(stat(instance_img.c_str(), &after_stat), 0);
  EXPECT_EQ(after_stat.st_ino, before_stat.st_ino);
  EXPECT_EQ(after_stat.st_size, before_stat.st_size);
  EXPECT_EQ(fs::last_write_time(instance_img), past_time);
}

TEST_F(DataImageTest, RecreatesEmptyNewDataImage) {
  const fs::path build_img = temp_dir_ / "build_userdata.img";
  const fs::path instance_img = temp_dir_ / "userdata.img";
  {
    std::ofstream empty(instance_img, std::ios::binary);
  }
  ASSERT_EQ(fs::file_size(instance_img), 0);

  CuttlefishConfig config;
  auto instance = config.ForInstance(1);
  instance.set_data_policy(DataImagePolicy::AlwaysCreate);
  instance.set_data_image(build_img.string());
  instance.set_new_data_image(instance_img.string());
  instance.set_blank_data_image_mb(2);

  ASSERT_THAT(InitializeDataImage(std::as_const(config).ForInstance(1)),
              IsOk());
  EXPECT_EQ(fs::file_size(instance_img), uint64_t{2} << 20);
}

}  // namespace
}  // namespace cuttlefish
