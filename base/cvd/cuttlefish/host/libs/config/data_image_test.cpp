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

#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>

#include <cstdint>
#include <string>

#include "absl/strings/str_cat.h"
#include "android-base/file.h"
#include "gtest/gtest.h"

#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/data_image_policy.h"
#include "cuttlefish/posix/stat.h"
#include "cuttlefish/result/assert.h"

namespace cuttlefish {
namespace {

constexpr time_t kPastMtimeSec = 1000000;

CuttlefishConfig MakeDataImageConfig(const std::string& root_dir,
                                     const DataImagePolicy policy,
                                     const std::string& build_img,
                                     const std::string& instance_img) {
  CuttlefishConfig config;
  config.set_root_dir(root_dir);
  CuttlefishConfig::MutableInstanceSpecific instance = config.ForInstance(1);
  instance.set_data_policy(policy);
  instance.set_data_image(build_img);
  instance.set_new_data_image(instance_img);
  instance.set_blank_data_image_mb(2);
  return config;
}

TEST(DataImageTest, PreservesExistingAndRecreatesEmptyNewDataImage) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0');
  const std::string build_img =
      absl::StrCat(temp_dir.path, "/build_userdata.img");
  const std::string instance_img = absl::StrCat(temp_dir.path, "/userdata.img");
  CF_ASSERT(WriteNewFile(build_img, "prebuilt"));
  CF_ASSERT(WriteNewFile(instance_img, ""));

  const CuttlefishConfig always_create = MakeDataImageConfig(
      temp_dir.path, DataImagePolicy::AlwaysCreate, build_img, instance_img);
  CF_ASSERT(InitializeDataImage(always_create.ForInstance(1)));

  const struct timespec past[2] = {{.tv_sec = kPastMtimeSec, .tv_nsec = 0},
                                   {.tv_sec = kPastMtimeSec, .tv_nsec = 0}};
  ASSERT_EQ(utimensat(AT_FDCWD, instance_img.c_str(), past, 0), 0);
  const struct stat before = CF_ASSERT(Stat(instance_img));
  ASSERT_EQ(before.st_size, int64_t{2} << 20);

  // Preserved across both AlwaysCreate and UseExisting (missing build image).
  CF_ASSERT(InitializeDataImage(always_create.ForInstance(1)));
  const CuttlefishConfig missing_build = MakeDataImageConfig(
      temp_dir.path, DataImagePolicy::UseExisting,
      absl::StrCat(temp_dir.path, "/missing.img"), instance_img);
  CF_ASSERT(InitializeDataImage(missing_build.ForInstance(1)));

  const struct stat after = CF_ASSERT(Stat(instance_img));
  EXPECT_EQ(after.st_ino, before.st_ino);
  EXPECT_EQ(after.st_size, before.st_size);
  EXPECT_EQ(after.st_mtime, kPastMtimeSec);
}

TEST(DataImageTest, PreservesPrebuiltWhenResumingCompositeDisk) {
  const TemporaryDir temp_dir;
  ASSERT_NE(temp_dir.path[0], '\0');
  const std::string build_img =
      absl::StrCat(temp_dir.path, "/build_userdata.img");
  const std::string instance_img = absl::StrCat(temp_dir.path, "/userdata.img");
  CF_ASSERT(WriteNewFile(build_img, "prebuilt"));
  const CuttlefishConfig config = MakeDataImageConfig(
      temp_dir.path, DataImagePolicy::AlwaysCreate, build_img, instance_img);
  ASSERT_EQ(mkdir(absl::StrCat(temp_dir.path, "/instances").c_str(), 0700), 0);
  ASSERT_EQ(
      mkdir(absl::StrCat(temp_dir.path, "/instances/cvd-1").c_str(), 0700), 0);
  CF_ASSERT(WriteNewFile(config.ForInstance(1).os_composite_disk_path(),
                         "composite"));
  CF_ASSERT(InitializeDataImage(config.ForInstance(1)));
  EXPECT_FALSE(Stat(instance_img).has_value());
}

}  // namespace
}  // namespace cuttlefish
