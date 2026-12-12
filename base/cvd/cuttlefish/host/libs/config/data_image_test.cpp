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

#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>

#include "android-base/file.h"
#include "gtest/gtest.h"

#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/data_image_policy.h"
#include "cuttlefish/posix/stat.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {
namespace {

namespace fs = std::filesystem;

CuttlefishConfig MakeDataImageConfig(const DataImagePolicy policy,
                                     const fs::path& build_img,
                                     const fs::path& instance_img,
                                     const int blank_data_image_mb) {
  CuttlefishConfig config;
  CuttlefishConfig::MutableInstanceSpecific instance = config.ForInstance(1);
  instance.set_data_policy(policy);
  instance.set_data_image(build_img.string());
  instance.set_new_data_image(instance_img.string());
  instance.set_blank_data_image_mb(blank_data_image_mb);
  return config;
}

TEST(DataImageTest, CreatesBlankImageWhenAlwaysCreateAndMissing) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0') << "TemporaryDir creation failed";
  const fs::path root(temp_dir.path);
  const fs::path build_img = root / "build_userdata.img";
  const fs::path instance_img = root / "userdata.img";

  const CuttlefishConfig config = MakeDataImageConfig(
      DataImagePolicy::AlwaysCreate, build_img, instance_img, 2);

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  ASSERT_TRUE(fs::exists(instance_img));
  EXPECT_EQ(fs::file_size(instance_img), uint64_t{2} << 20);
}

TEST(DataImageTest, PreservesExistingNewDataImageWhenAlwaysCreate) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0') << "TemporaryDir creation failed";
  const fs::path root(temp_dir.path);
  const fs::path build_img = root / "build_userdata.img";
  const fs::path instance_img = root / "userdata.img";
  CF_ASSERT(WriteNewFile(build_img.string(), "prebuilt"));

  const CuttlefishConfig config = MakeDataImageConfig(
      DataImagePolicy::AlwaysCreate, build_img, instance_img, 2);

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  const fs::file_time_type past_time =
      fs::last_write_time(instance_img) - std::chrono::minutes(5);
  fs::last_write_time(instance_img, past_time);
  const struct stat before_stat = CF_ASSERT(Stat(instance_img.string()));

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  const struct stat after_stat = CF_ASSERT(Stat(instance_img.string()));
  EXPECT_EQ(after_stat.st_ino, before_stat.st_ino);
  EXPECT_EQ(after_stat.st_size, before_stat.st_size);
  EXPECT_EQ(fs::last_write_time(instance_img), past_time);
}

TEST(DataImageTest, PreservesExistingNewDataImageWhenBuildImageMissing) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0') << "TemporaryDir creation failed";
  const fs::path root(temp_dir.path);
  const fs::path missing_build_img = root / "missing_userdata.img";
  const fs::path instance_img = root / "userdata.img";

  const CuttlefishConfig config = MakeDataImageConfig(
      DataImagePolicy::UseExisting, missing_build_img, instance_img, 2);

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  const fs::file_time_type past_time =
      fs::last_write_time(instance_img) - std::chrono::minutes(5);
  fs::last_write_time(instance_img, past_time);
  const struct stat before_stat = CF_ASSERT(Stat(instance_img.string()));

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  const struct stat after_stat = CF_ASSERT(Stat(instance_img.string()));
  EXPECT_EQ(after_stat.st_ino, before_stat.st_ino);
  EXPECT_EQ(after_stat.st_size, before_stat.st_size);
  EXPECT_EQ(fs::last_write_time(instance_img), past_time);
}

TEST(DataImageTest, RecreatesEmptyNewDataImage) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0') << "TemporaryDir creation failed";
  const fs::path root(temp_dir.path);
  const fs::path build_img = root / "build_userdata.img";
  const fs::path instance_img = root / "userdata.img";
  CF_ASSERT(WriteNewFile(instance_img.string(), ""));
  ASSERT_EQ(fs::file_size(instance_img), 0);

  const CuttlefishConfig config = MakeDataImageConfig(
      DataImagePolicy::AlwaysCreate, build_img, instance_img, 2);

  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  EXPECT_EQ(fs::file_size(instance_img), uint64_t{2} << 20);
}

}  // namespace
}  // namespace cuttlefish
