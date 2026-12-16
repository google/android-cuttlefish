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

#include "cuttlefish/host/commands/assemble_cvd/disk/android_composite_disk_config.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "android-base/file.h"
#include "gflags/gflags.h"
#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/commands/assemble_cvd/android_build/fake_android_build.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/image_file.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/image_aggregator/image_aggregator.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_matchers.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Field;
using ::testing::Matcher;
using ::testing::Not;

Matcher<ImagePartition> Partition(const std::string& label,
                                  const std::string& path) {
  return AllOf(Field(&ImagePartition::label, label),
               Field(&ImagePartition::image_file_path, path));
}

class FakeImageFile : public ImageFile {
 public:
  FakeImageFile(std::string name, std::string path)
      : name_(std::move(name)), path_(std::move(path)) {}

  std::string Name() const override { return name_; }
  Result<std::string> Generate() override { return path_; }
  Result<std::string> Path() const override { return path_; }

 private:
  std::string name_;
  std::string path_;
};

class AndroidCompositeDiskConfigTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_NE(dummy_img_.fd, -1);
    google::SetCommandLineOption("system_image_dir",
                                 ::testing::TempDir().c_str());

    CuttlefishConfig::MutableInstanceSpecific instance = config_.ForInstance(1);
    instance.set_super_image(dummy_img_.path);
    instance.set_data_image(dummy_img_.path);
    instance.set_vbmeta_image(dummy_img_.path);
    instance.set_vbmeta_system_image(dummy_img_.path);
    instance.set_new_vendor_boot_image(dummy_img_.path);

    image_files_.push_back(
        std::make_unique<FakeImageFile>("metadata", dummy_img_.path));
    image_files_.push_back(
        std::make_unique<FakeImageFile>("misc", dummy_img_.path));
  }

  Result<std::vector<ImagePartition>> DiskConfig(
      FakeAndroidBuild& android_build) const {
    const SystemImageDirFlag system_image_dir =
        CF_EXPECT(SystemImageDirFlag::FromGlobalGflags());
    return AndroidCompositeDiskConfig(config_.ForInstance(1), image_files_,
                                      android_build, system_image_dir);
  }

  google::FlagSaver flag_saver_;
  TemporaryFile dummy_img_{::testing::TempDir()};
  CuttlefishConfig config_;
  std::vector<std::unique_ptr<ImageFile>> image_files_;
};

TEST_F(AndroidCompositeDiskConfigTest, UsesBuildVvmtruststoreWhenFlagUnset) {
  TemporaryFile build_vvm(::testing::TempDir());
  TemporaryFile preprov_vvm(::testing::TempDir());
  ASSERT_NE(build_vvm.fd, -1);
  ASSERT_NE(preprov_vvm.fd, -1);

  FakeAndroidBuild android_build;
  android_build.SetPhysicalPartitions(
      {"vvmtruststore", "vvmtruststore_preprovisioned_1"});
  android_build.AddExtractedImage("vvmtruststore", build_vvm.path);
  android_build.AddExtractedImage("vvmtruststore_preprovisioned_1",
                                  preprov_vvm.path);

  EXPECT_THAT(
      DiskConfig(android_build),
      IsOkAndValue(AllOf(Contains(Partition("vvmtruststore", build_vvm.path)),
                         Contains(Partition("vvmtruststore_preprovisioned_1",
                                            preprov_vvm.path)))));
}

TEST_F(AndroidCompositeDiskConfigTest, ExplicitFlagOverridesAndSkipsBuild) {
  TemporaryFile flag_vvm(::testing::TempDir());
  ASSERT_NE(flag_vvm.fd, -1);
  config_.ForInstance(1).set_vvmtruststore_path(flag_vvm.path);

  FakeAndroidBuild android_build;
  android_build.SetPhysicalPartitions({"vvmtruststore"});
  android_build.AddMissingImage("vvmtruststore");

  EXPECT_THAT(
      DiskConfig(android_build),
      IsOkAndValue(Contains(Partition("vvmtruststore", flag_vvm.path))));
}

TEST_F(AndroidCompositeDiskConfigTest, OmitsVvmtruststoreWhenAbsent) {
  FakeAndroidBuild android_build;
  android_build.SetPhysicalPartitions({});

  EXPECT_THAT(DiskConfig(android_build),
              IsOkAndValue(Not(
                  Contains(Field(&ImagePartition::label, "vvmtruststore")))));
}

TEST_F(AndroidCompositeDiskConfigTest, OmitsVvmtruststoreWhenFlagPathMissing) {
  TemporaryFile build_vvm(::testing::TempDir());
  ASSERT_NE(build_vvm.fd, -1);
  config_.ForInstance(1).set_vvmtruststore_path(::testing::TempDir() +
                                                "/missing_vvmtruststore.img");

  FakeAndroidBuild android_build;
  android_build.SetPhysicalPartitions({"vvmtruststore"});
  android_build.AddExtractedImage("vvmtruststore", build_vvm.path);

  EXPECT_THAT(DiskConfig(android_build),
              IsOkAndValue(Not(
                  Contains(Field(&ImagePartition::label, "vvmtruststore")))));
}

}  // namespace
}  // namespace cuttlefish
