/*
 * Copyright (C) 2019 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/disk/android_composite_disk_config.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/assemble_cvd/android_build/android_build.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/image_file.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/build_super_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/image_aggregator/gpt_type_guid.h"
#include "cuttlefish/host/libs/image_aggregator/image_aggregator.h"
#include "cuttlefish/host/libs/image_aggregator/super_builder.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// Defined as constants to avoid typos in repeated names
constexpr struct {
  absl::string_view android_esp = "android_esp";
  absl::string_view boot = "boot";
  absl::string_view hibernation = "hibernation";
  absl::string_view init_boot = "init_boot";
  absl::string_view metadata = "metadata";
  absl::string_view misc = "misc";
  absl::string_view pvmfw = "pvmfw";
  absl::string_view super = "super";
  absl::string_view userdata = "userdata";
  absl::string_view vbmeta = "vbmeta";
  absl::string_view vbmeta_system = "vbmeta_system";
  absl::string_view vbmeta_system_dlkm = "vbmeta_system_dlkm";
  absl::string_view vbmeta_vendor_dlkm = "vbmeta_vendor_dlkm";
  absl::string_view vendor_boot = "vendor_boot";
  absl::string_view vvmtruststore = "vvmtruststore";
} kPartitions;

std::optional<ImagePartition> HibernationImage(
    const SystemImageDirFlag& system_image_dir,
    const CuttlefishConfig::InstanceSpecific& instance) {
  std::string path = AbsolutePath(system_image_dir.ForIndex(instance.index()) +
                                  "/hibernation_swap.img");
  ImagePartition image = ImagePartition{
      .label = "hibernation",
      .image_file_path = path,
  };
  return FileExists(path) ? std::optional<ImagePartition>(image) : std::nullopt;
}

struct CustomPartitionSpec {
  std::string label;
  std::string path;
  bool ab_enabled;
};

Result<CustomPartitionSpec> ParseCustomPartitionSpec(std::string_view spec,
                                                     int index) {
  std::string label;
  std::string path;
  bool ab_enabled = false;

  // Key=value format: "name=oem,path=./oem.img,ab=true"
  if (spec.find('=') != std::string_view::npos) {
    std::vector<std::string_view> kvpairs = absl::StrSplit(spec, ',');
    for (const auto& kvpair : kvpairs) {
      std::vector<std::string_view> kv = absl::StrSplit(kvpair, '=');
      CF_EXPECTF(kv.size() == 2,
                 "Invalid key=value pair '{}' in custom partition spec '{}'",
                 kvpair, spec);
      std::string_view key = kv[0];
      std::string_view value = kv[1];
      if (key == "name") {
        label = std::string(value);
      } else if (key == "path") {
        path = std::string(value);
      } else if (key == "ab") {
        CF_EXPECTF(value == "true" || value == "false",
                   "Invalid value '{}' for key 'ab' in custom partition spec "
                   "'{}'. Expected 'true' or 'false'",
                   value, spec);
        ab_enabled = (value == "true");
      } else {
        return CF_ERRF("Unknown key '{}' in custom partition spec '{}'. "
                       "Valid keys are: name, path, ab",
                       key, spec);
      }
    }
    CF_EXPECTF(!path.empty(),
               "Missing required 'path' key in custom partition spec '{}'",
               spec);
    if (label.empty()) {
      label = index > 0 ? "custom_" + std::to_string(index) : "custom";
    }
  } else {
    // Legacy format: plain path only
    label = index > 0 ? "custom_" + std::to_string(index) : "custom";
    path = std::string(spec);
  }

  return CustomPartitionSpec{
      .label = std::move(label),
      .path = std::move(path),
      .ab_enabled = ab_enabled,
  };
}

}  // namespace

Result<std::vector<ImagePartition>> AndroidCompositeDiskConfig(
    const CuttlefishConfig::InstanceSpecific& instance,
    const std::vector<std::unique_ptr<ImageFile>>& image_files,
    AndroidBuild& android_build, const SystemImageDirFlag& system_image_dir) {
  std::vector<ImagePartition> partitions;

  const std::set<absl::string_view> ab_partitions = {
      kPartitions.boot,
      kPartitions.init_boot,
      kPartitions.pvmfw,
      kPartitions.vbmeta,
      kPartitions.vbmeta_system,
      kPartitions.vbmeta_system_dlkm,
      kPartitions.vbmeta_vendor_dlkm,
      kPartitions.vendor_boot,
  };

  const std::set<absl::string_view> optional_partitions = {
      kPartitions.android_esp,        kPartitions.init_boot,
      kPartitions.vbmeta_vendor_dlkm, kPartitions.vbmeta_system_dlkm,
      kPartitions.hibernation,        kPartitions.vvmtruststore,
  };

  const std::set<absl::string_view> efi_partitions = {
      kPartitions.android_esp,
  };

  std::map<std::string, std::string> primary_paths = {
      {std::string(kPartitions.android_esp), ""},
      {std::string(kPartitions.init_boot), instance.init_boot_image()},
      {std::string(kPartitions.metadata), ""},
      {std::string(kPartitions.misc), ""},
      {std::string(kPartitions.super), instance.new_super_image()},
      {std::string(kPartitions.userdata), instance.new_data_image()},
      {std::string(kPartitions.vbmeta), instance.new_vbmeta_image()},
      {std::string(kPartitions.vbmeta_system), instance.vbmeta_system_image()},
      {std::string(kPartitions.vbmeta_system_dlkm),
       instance.new_vbmeta_system_dlkm_image()},
      {std::string(kPartitions.vbmeta_vendor_dlkm),
       instance.new_vbmeta_vendor_dlkm_image()},
      {std::string(kPartitions.vendor_boot), instance.new_vendor_boot_image()},
  };

  std::string vvmtruststore_path = instance.vvmtruststore_path();
  if (!vvmtruststore_path.empty()) {
    primary_paths.emplace(std::string(kPartitions.vvmtruststore),
                          std::move(vvmtruststore_path));
  }

  for (std::string partition : CF_EXPECT(android_build.PhysicalPartitions())) {
    if (const auto it = primary_paths.find(partition);
        it != primary_paths.end() && !it->second.empty() &&
        FileExists(it->second)) {
      continue;
    }
    std::string path = CF_EXPECT(android_build.ImageFile(partition));
    primary_paths.try_emplace(std::move(partition), std::move(path));
  }

  const std::map<absl::string_view, std::string> fallback_paths = {
      {kPartitions.super, instance.super_image()},
      {kPartitions.vbmeta, instance.vbmeta_image()},
      {kPartitions.vbmeta_vendor_dlkm, instance.vbmeta_vendor_dlkm_image()},
      {kPartitions.vbmeta_system_dlkm, instance.vbmeta_system_dlkm_image()},
      {kPartitions.userdata, instance.data_image()},
  };

  std::map<std::string, std::string, std::less<void>> dynamic_paths;
  for (const auto& image_file : image_files) {
    const auto& [it, inserted] = dynamic_paths.emplace(
        image_file->Name(), CF_EXPECT(image_file->Path()));
    CF_EXPECTF(!!inserted, "Duplicate images for '{}'", image_file->Name());
  }

  const BuildSuperImageFlag build_super_image =
      CF_EXPECT(BuildSuperImageFlag::FromGlobalGflags());

  for (const auto& [partition, path] : primary_paths) {
    std::string path_used;
    if (partition == "super" && build_super_image.ForIndex(instance.index())) {
      CompositeSuperImageBuilder super_builder;

      const std::string super_from_build =
          CF_EXPECT(android_build.ImageFile("super"));
      super_builder.BlockDeviceSize(FileSize(super_from_build));

      const std::set<std::string, std::less<void>> system_partitions =
          CF_EXPECT(android_build.SystemPartitions());
      const std::set<std::string, std::less<void>> vendor_partitions =
          CF_EXPECT(android_build.VendorPartitions());
      for (const std::string& logical :
           CF_EXPECT(android_build.LogicalPartitions())) {
        const std::string path = CF_EXPECT(android_build.ImageFile(logical));
        if (system_partitions.count(logical)) {
          super_builder.SystemPartition(logical, path);
        } else {
          super_builder.VendorPartition(logical, path);
        }
      }
      // TODO: b/480197663: system_other should be written as system_b
      path_used = CF_EXPECT(super_builder.WriteToDirectory(
          instance.instance_dir(), "super_composite.img", "super_header.img"));
    } else if (auto it = dynamic_paths.find(partition);
               it != dynamic_paths.end()) {
      path_used = it->second;
    } else if (FileExists(path)) {
      path_used = path;
    } else if (auto it = fallback_paths.find(partition);
               it != fallback_paths.end() && FileExists(it->second)) {
      path_used = it->second;
    } else if (optional_partitions.count(partition)) {
      continue;
    } else {
      return CF_ERRF("Could not find file for partition '{}'", partition);
    }

    GptPartitionType type = efi_partitions.count(partition) > 0
                                ? GptPartitionType::kEfiSystemPartition
                                : GptPartitionType::kLinuxFilesystem;

    if (ab_partitions.count(partition)) {
      partitions.emplace_back(ImagePartition{
          .label = absl::StrCat(partition, "_a"),
          .image_file_path = AbsolutePath(path_used),
          .type = type,
      });
      partitions.emplace_back(ImagePartition{
          .label = absl::StrCat(partition, "_b"),
          .image_file_path = AbsolutePath(path_used),
          .type = type,
      });
    } else {
      partitions.emplace_back(ImagePartition{
          .label = std::string(partition),
          .image_file_path = AbsolutePath(path_used),
          .type = type,
      });
    }
  }

  std::optional<ImagePartition> hibernation_partition =
      HibernationImage(system_image_dir, instance);
  if (hibernation_partition) {
    partitions.push_back(std::move(*hibernation_partition));
  }

  const auto custom_partition_path = instance.custom_partition_path();
  if (!custom_partition_path.empty()) {
    std::vector<absl::string_view> custom_partition_paths =
        absl::StrSplit(custom_partition_path, ';');
    for (int i = 0; i < custom_partition_paths.size(); i++) {
      CustomPartitionSpec spec =
          CF_EXPECT(ParseCustomPartitionSpec(custom_partition_paths[i], i));
      if (spec.ab_enabled) {
        VLOG(1) << "Adding custom partition: " << spec.label + "_a";
        partitions.push_back(ImagePartition{
            .label = spec.label + "_a",
            .image_file_path = AbsolutePath(spec.path),
        });
        VLOG(1) << "Adding custom partition: " << spec.label + "_b";
        partitions.push_back(ImagePartition{
            .label = spec.label + "_b",
            .image_file_path = AbsolutePath(spec.path),
        });
      } else {
        VLOG(1) << "Adding custom partition: " << spec.label;
        partitions.push_back(ImagePartition{
            .label = spec.label,
            .image_file_path = AbsolutePath(spec.path),
        });
      }
    }
  }

  return partitions;
}

}  // namespace cuttlefish
