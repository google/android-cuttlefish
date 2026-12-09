//
// Copyright (C) 2020 The Android Open Source Project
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

#include "misc_info.h"

#include <algorithm>
#include <array>
#include <functional>
#include <iterator>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/libs/avb/avb.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kAvbVbmetaAlgorithm[] = "avb_vbmeta_algorithm";
constexpr char kAvbVbmetaArgs[] = "avb_vbmeta_args";
constexpr char kAvbVbmetaKeyPath[] = "avb_vbmeta_key_path";
constexpr char kDynamicPartitions[] = "dynamic_partition_list";
constexpr char kRollbackIndexSuffix[] = "_rollback_index_location";
constexpr char kSuperBlockDevices[] = "super_block_devices";
constexpr char kSuperPartitionGroups[] = "super_partition_groups";
constexpr char kUseDynamicPartitions[] = "use_dynamic_partitions";
constexpr char kRsa2048Algorithm[] = "SHA256_RSA2048";
constexpr char kRsa4096Algorithm[] = "SHA256_RSA4096";
constexpr std::array kNonPartitionKeysToMerge = {
    "ab_update", "default_system_dev_certificate"};
// based on build/make/tools/releasetools/common.py:AVB_PARTITIONS
//
// Partitions covered by one of the build's chained vbmeta_* partitions (for
// example system_dlkm through vbmeta_system_dlkm) are skipped in
// GetVbmetaArgs, so listing them here only matters for builds that verify
// them from the top-level vbmeta image (e.g., Android 14 vendor builds or
// targets mounting vendor_dlkm unchained).
constexpr std::array kVbmetaPartitions = {"boot",
                                          "init_boot",
                                          "odm",
                                          "odm_dlkm",
                                          "system_dlkm",
                                          "vbmeta_system",
                                          "vbmeta_system_dlkm",
                                          "vbmeta_vendor_dlkm",
                                          "vendor",
                                          "vendor_boot",
                                          "vendor_dlkm"};

Result<std::string> GetExpected(const MiscInfo& misc_info,
                                const std::string& key) {
  auto lookup = misc_info.find(key);
  CF_EXPECTF(lookup != misc_info.end(),
             "Unable to retrieve expected value from key: {}", key);
  return lookup->second;
}

std::string MergePartitionLists(const std::string& vendor,
                                const std::string& system,
                                const std::set<std::string>& extracted_images) {
  const std::string full_string = fmt::format("{} {}", vendor, system);
  // std::set removes duplicates and orders the elements, which we want
  const std::set<std::string> full_set =
      absl::StrSplit(full_string, ' ', absl::SkipEmpty());
  std::set<std::string> filtered_set;
  std::set_intersection(full_set.cbegin(), full_set.cend(),
                        extracted_images.cbegin(), extracted_images.cend(),
                        std::inserter(filtered_set, filtered_set.begin()));
  return absl::StrJoin(filtered_set, " ");
}

std::string GetPartitionList(const MiscInfo& vendor_info,
                             const MiscInfo& system_info,
                             const std::string& key,
                             const std::set<std::string>& extracted_images) {
  std::string vendor_list = GetExpected(vendor_info, key).value_or("");
  std::string system_list = GetExpected(system_info, key).value_or("");
  return MergePartitionLists(vendor_list, system_list, extracted_images);
}

std::vector<std::string> GeneratePartitionKeys(const std::string& name) {
  std::vector<std::string> result;
  result.emplace_back("avb_" + name);
  result.emplace_back("avb_" + name + "_algorithm");
  result.emplace_back("avb_" + name + "_key_path");
  result.emplace_back("avb_" + name + kRollbackIndexSuffix);
  result.emplace_back("avb_" + name + "_hashtree_enable");
  result.emplace_back("avb_" + name + "_add_hashtree_footer_args");
  result.emplace_back(name + "_disable_sparse");
  result.emplace_back("building_" + name + "_image");
  auto fs_type_key = name + "_fs_type";
  if (name == "system") {
    fs_type_key = "fs_type";
  }
  result.emplace_back(fs_type_key);
  return result;
}

Result<int> ResolveRollbackIndexConflicts(
    const std::string& index_string,
    const std::unordered_set<int> used_indices) {
  int index;
  CF_EXPECTF(absl::SimpleAtoi(index_string, &index),
             "Unable to parse value {} to string.  Maybe a wrong or bad value "
             "read for the rollback index?",
             index_string);
  while (Contains(used_indices, index)) {
    ++index;
  }
  return index;
}

Result<std::string> GetKeyPath(const absl::string_view algorithm) {
  if (algorithm == kRsa4096Algorithm) {
    return TestKeyRsa4096();
  } else if (algorithm == kRsa2048Algorithm) {
    return TestKeyRsa2048();
  } else {
    return CF_ERR("Unexpected algorithm.  No key available.");
  }
}

Result<std::string> GetPubKeyPath(const absl::string_view algorithm) {
  if (algorithm == kRsa4096Algorithm) {
    return TestPubKeyRsa4096();
  } else if (algorithm == kRsa2048Algorithm) {
    return TestPubKeyRsa2048();
  } else {
    return CF_ERR("Unexpected algorithm.  No key available.");
  }
}

// Returns the partitions whose descriptors live in one of the build's chained
// vbmeta_* partitions, as listed in the "avb_<vbmeta_partition>" misc_info
// values (e.g. "avb_vbmeta_system_dlkm=system_dlkm"). Like
// build/make/tools/releasetools/add_img_to_target_files.py, these must not be
// included in the top-level vbmeta image a second time.
std::set<std::string, std::less<void>> ChainedVbmetaSubPartitions(
    const MiscInfo& misc_info) {
  std::set<std::string, std::less<void>> result;
  for (const char* const partition : kVbmetaPartitions) {
    if (!absl::StartsWith(partition, "vbmeta_") ||
        !misc_info.contains(absl::StrCat("avb_", partition, "_key_path"))) {
      continue;
    }
    const MiscInfo::const_iterator covered_partitions =
        misc_info.find(absl::StrCat("avb_", partition));
    if (covered_partitions == misc_info.end()) {
      continue;
    }
    for (const absl::string_view covered :
         absl::StrSplit(covered_partitions->second, ' ', absl::SkipEmpty())) {
      result.emplace(covered);
    }
  }
  return result;
}

}  // namespace

// based on build/make/tools/releasetools/merge/merge_target_files.py
Result<MiscInfo> GetCombinedDynamicPartitions(
    const MiscInfo& vendor_info, const MiscInfo& system_info,
    const std::set<std::string>& extracted_images) {
  auto vendor_use_dp =
      CF_EXPECT(GetExpected(vendor_info, kUseDynamicPartitions));
  CF_EXPECTF(vendor_use_dp == "true", "Vendor build must have {}=true",
             kUseDynamicPartitions);
  auto system_use_dp =
      CF_EXPECT(GetExpected(system_info, kUseDynamicPartitions));
  CF_EXPECTF(system_use_dp == "true", "System build must have {}=true",
             kUseDynamicPartitions);
  MiscInfo result;
  // copy where both files are equal
  for (const auto& key_val : vendor_info) {
    const auto value_result = GetExpected(system_info, key_val.first);
    if (value_result.has_value() && *value_result == key_val.second) {
      result[key_val.first] = key_val.second;
    }
  }

  result[kDynamicPartitions] = GetPartitionList(
      vendor_info, system_info, kDynamicPartitions, extracted_images);

  const auto block_devices_result =
      GetExpected(vendor_info, kSuperBlockDevices);
  if (block_devices_result.has_value()) {
    result[kSuperBlockDevices] = *block_devices_result;
    for (absl::string_view block_device :
         absl::StrSplit(result[kSuperBlockDevices], ' ', absl::SkipEmpty())) {
      const std::string key =
          absl::StrCat("super_", block_device, "_device_size");
      result[key] = CF_EXPECT(GetExpected(vendor_info, key));
    }
  }

  result[kSuperPartitionGroups] =
      CF_EXPECT(GetExpected(vendor_info, kSuperPartitionGroups));
  for (absl::string_view group :
       absl::StrSplit(result[kSuperPartitionGroups], ' ', absl::SkipEmpty())) {
    const auto group_size_key = absl::StrCat("super_", group, "_group_size");
    result[group_size_key] =
        CF_EXPECT(GetExpected(vendor_info, group_size_key));

    const auto partition_list_key =
        absl::StrCat("super_", group, "_partition_list");
    result[partition_list_key] = GetPartitionList(
        vendor_info, system_info, partition_list_key, extracted_images);
  }

  // TODO(chadreynolds): add vabc_cow_version logic if we need to support older
  // builds
  for (const auto& key :
       {"virtual_ab", "virtual_ab_retrofit", "lpmake", "super_metadata_device",
        "super_partition_error_limit", "super_partition_size"}) {
    const auto value_result = GetExpected(vendor_info, key);
    if (value_result.has_value()) {
      result[key] = *value_result;
    }
  }
  return std::move(result);
}

Result<MiscInfo> MergeMiscInfos(
    const MiscInfo& vendor_info, const MiscInfo& system_info,
    const MiscInfo& combined_dp_info,
    const std::vector<std::string>& system_partitions) {
  // the combined misc info uses the vendor values as defaults
  MiscInfo result = vendor_info;
  std::unordered_set<int> used_indices;
  for (const auto& partition : system_partitions) {
    for (const auto& key : GeneratePartitionKeys(partition)) {
      if (!Contains(system_info, key)) {
        continue;
      }
      auto system_value = system_info.find(key)->second;
      // avb_<partition>_rollback_index_location values can conflict across
      // different builds
      if (absl::EndsWith(key, kRollbackIndexSuffix)) {
        const auto index = CF_EXPECT(
            ResolveRollbackIndexConflicts(system_value, used_indices));
        used_indices.insert(index);
        system_value = std::to_string(index);
      }
      result[key] = system_value;
    }
  }
  for (const auto& key : kNonPartitionKeysToMerge) {
    const auto value_result = GetExpected(system_info, key);
    if (value_result.has_value()) {
      result[key] = *value_result;
    }
  }
  for (const auto& key_val : combined_dp_info) {
    result[key_val.first] = key_val.second;
  }
  return std::move(result);
}

Result<VbmetaArgs> GetVbmetaArgs(const MiscInfo& misc_info,
                                 const std::string& image_path) {
  // The key_path value should exist, but it is a build system path
  // We use a host artifacts relative path instead
  CF_EXPECT(Contains(misc_info, kAvbVbmetaKeyPath));
  const auto algorithm = CF_EXPECT(GetExpected(misc_info, kAvbVbmetaAlgorithm));
  auto result = VbmetaArgs{
      .algorithm = algorithm,
      .key_path = CF_EXPECT(GetKeyPath(algorithm)),
  };
  // must split and add --<flag> <arg> arguments(non-equals format) separately
  // due to how Command.AddParameter handles each argument
  const auto extra_args_result = GetExpected(misc_info, kAvbVbmetaArgs);
  if (extra_args_result.has_value()) {
    for (absl::string_view arg :
         absl::StrSplit(*extra_args_result, ' ', absl::SkipEmpty())) {
      result.extra_arguments.emplace_back(arg);
    }
  }

  const std::set<std::string, std::less<void>> chained_sub_partitions =
      ChainedVbmetaSubPartitions(misc_info);
  for (const char* const partition : kVbmetaPartitions) {
    // The key_path value should exist, but it is a build system path
    // We use a host artifacts relative path instead
    if (Contains(misc_info, fmt::format("avb_{}_key_path", partition))) {
      const std::string partition_algorithm = CF_EXPECT(
          GetExpected(misc_info, fmt::format("avb_{}_algorithm", partition)));
      result.chained_partitions.emplace_back(ChainPartition{
          .name = partition,
          .rollback_index = CF_EXPECT(GetExpected(
              misc_info,
              fmt::format("avb_{}_rollback_index_location", partition))),
          .key_path = CF_EXPECT(GetPubKeyPath(partition_algorithm)),
      });
    } else if (chained_sub_partitions.contains(partition)) {
      VLOG(0) << "Not including " << partition
              << " in vbmeta: it is verified through a chained vbmeta "
                 "partition";
    } else {
      const std::string partition_image =
          absl::StrCat(image_path, "/IMAGES/", partition, ".img");
      if (FileExists(partition_image)) {
        result.included_partitions.emplace_back(partition_image);
      } else {
        VLOG(0) << "Not including " << partition
                << " in vbmeta: " << partition_image << " does not exist";
      }
    }
  }
  return result;
}

}  // namespace cuttlefish
