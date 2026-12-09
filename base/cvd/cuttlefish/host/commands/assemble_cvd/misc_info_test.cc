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

#include "cuttlefish/host/commands/assemble_cvd/misc_info.h"

#include <fstream>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "android-base/file.h"
#include "gmock/gmock-matchers.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/libs/avb/avb.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::ElementsAre;

constexpr char kRsa4096Algorithm[] = "SHA256_RSA4096";
constexpr char kTestKeyPath[] = "external/avb/test/data/testkey_rsa4096.pem";

void AddChainedPartition(MiscInfo& misc_info, const std::string& name,
                         const std::string& rollback_index_location,
                         const std::string& covered_partitions = "") {
  misc_info["avb_" + name + "_key_path"] = kTestKeyPath;
  misc_info["avb_" + name + "_algorithm"] = kRsa4096Algorithm;
  misc_info["avb_" + name + "_rollback_index_location"] =
      rollback_index_location;
  if (!covered_partitions.empty()) {
    misc_info["avb_" + name] = covered_partitions;
  }
}

// AVB subset of an Android 14 Cuttlefish misc_info.txt: system_dlkm is
// verified from the top-level vbmeta image, and there is no vbmeta_system_dlkm.
MiscInfo Android14MiscInfo() {
  MiscInfo misc_info = {
      {"avb_vbmeta_key_path", kTestKeyPath},
      {"avb_vbmeta_algorithm", kRsa4096Algorithm},
  };
  AddChainedPartition(misc_info, "boot", "2");
  AddChainedPartition(misc_info, "init_boot", "3");
  AddChainedPartition(misc_info, "vbmeta_system", "1",
                      "product system system_ext");
  AddChainedPartition(misc_info, "vbmeta_vendor_dlkm", "4", "vendor_dlkm");
  return misc_info;
}

// Android 15 and newer additionally chain system_dlkm through
// vbmeta_system_dlkm.
MiscInfo Android15MiscInfo() {
  MiscInfo misc_info = Android14MiscInfo();
  AddChainedPartition(misc_info, "vbmeta_system_dlkm", "5", "system_dlkm");
  return misc_info;
}

// AVB subset of an SDV Media Cuttlefish misc_info.txt: vendor_dlkm is verified
// from the top-level vbmeta image, and optional odm/dlkm vbmeta partitions are
// absent.
MiscInfo SdvMediaMiscInfo() {
  MiscInfo misc_info = {
      {"avb_vbmeta_key_path", kTestKeyPath},
      {"avb_vbmeta_algorithm", kRsa4096Algorithm},
      {"avb_vendor_dlkm_hashtree_enable", "true"},
  };
  AddChainedPartition(misc_info, "boot", "2");
  AddChainedPartition(misc_info, "init_boot", "3");
  AddChainedPartition(misc_info, "vbmeta_system", "1",
                      "product system system_ext");
  return misc_info;
}

class GetVbmetaArgsTest : public ::testing::Test {
 protected:
  void CreateImages(const std::vector<std::string>& partitions) {
    const std::string images_dir = absl::StrCat(ImageDir(), "/IMAGES");
    ASSERT_THAT(EnsureDirectoryExists(images_dir), IsOk());
    for (const std::string& partition : partitions) {
      std::ofstream image(absl::StrCat(images_dir, "/", partition, ".img"));
      image << partition;
      ASSERT_TRUE(image.good()) << "Failed to create " << partition << ".img";
    }
  }

  std::string ImageDir() const { return image_dir_.path; }

  static std::vector<std::string> ChainedPartitionNames(
      const VbmetaArgs& args) {
    std::vector<std::string> names;
    for (const ChainPartition& chained_partition : args.chained_partitions) {
      names.emplace_back(chained_partition.name);
    }
    return names;
  }

  std::vector<std::string> IncludedPartitionNames(
      const VbmetaArgs& args) const {
    const std::string prefix = absl::StrCat(ImageDir(), "/IMAGES/");
    std::vector<std::string> names;
    for (const std::string& image : args.included_partitions) {
      absl::string_view name = image;
      EXPECT_TRUE(absl::ConsumePrefix(&name, prefix)) << image;
      EXPECT_TRUE(absl::ConsumeSuffix(&name, ".img")) << image;
      names.emplace_back(name);
    }
    return names;
  }

 private:
  TemporaryDir image_dir_;
};

TEST_F(GetVbmetaArgsTest, SkipsPartitionsCoveredByChainedVbmetaPartitions) {
  CreateImages({"odm", "odm_dlkm", "system_dlkm", "vendor", "vendor_boot",
                "vendor_dlkm"});

  const Result<VbmetaArgs> args =
      GetVbmetaArgs(Android15MiscInfo(), ImageDir());

  ASSERT_THAT(args, IsOk());
  EXPECT_THAT(ChainedPartitionNames(*args),
              ElementsAre("boot", "init_boot", "vbmeta_system",
                          "vbmeta_system_dlkm", "vbmeta_vendor_dlkm"));
  EXPECT_THAT(IncludedPartitionNames(*args),
              ElementsAre("odm", "odm_dlkm", "vendor", "vendor_boot"));
}

TEST_F(GetVbmetaArgsTest, IncludesSystemDlkmWhenNotChainedAndSkipsMissing) {
  CreateImages({"odm", "odm_dlkm", "system_dlkm", "vendor", "vendor_boot",
                "vendor_dlkm"});

  const Result<VbmetaArgs> args =
      GetVbmetaArgs(Android14MiscInfo(), ImageDir());

  ASSERT_THAT(args, IsOk());
  EXPECT_THAT(
      ChainedPartitionNames(*args),
      ElementsAre("boot", "init_boot", "vbmeta_system", "vbmeta_vendor_dlkm"));
  EXPECT_THAT(
      IncludedPartitionNames(*args),
      ElementsAre("odm", "odm_dlkm", "system_dlkm", "vendor", "vendor_boot"));
}

TEST_F(GetVbmetaArgsTest, SkipsMissingOptionalPartitionImages) {
  CreateImages({"vendor"});

  const Result<VbmetaArgs> args =
      GetVbmetaArgs(Android14MiscInfo(), ImageDir());

  ASSERT_THAT(args, IsOk());
  EXPECT_THAT(IncludedPartitionNames(*args), ElementsAre("vendor"));
}

TEST_F(GetVbmetaArgsTest, IncludesUnchainedVendorDlkmForSdvMediaLayout) {
  CreateImages({"boot", "init_boot", "userdata", "vbmeta", "vendor",
                "vendor_boot", "vendor_dlkm"});

  const Result<VbmetaArgs> args = GetVbmetaArgs(SdvMediaMiscInfo(), ImageDir());

  ASSERT_THAT(args, IsOk());
  EXPECT_THAT(ChainedPartitionNames(*args),
              ElementsAre("boot", "init_boot", "vbmeta_system"));
  EXPECT_THAT(IncludedPartitionNames(*args),
              ElementsAre("vendor", "vendor_boot", "vendor_dlkm"));
}

}  // namespace
}  // namespace cuttlefish
