/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/disk/ap_composite_disk.h"

#include <stddef.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <ios>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/copy.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/disk_builder.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/data_image.h"
#include "cuttlefish/host/libs/image_aggregator/image_aggregator.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/process/execute.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

bool ShouldBuildApOverlay(const CuttlefishConfig& config) {
  return FileExists(DefaultHostArtifactsPath("etc/openwrt/shared/rc.local")) &&
         (absl::EndsWith(config.ap_rootfs_image(),
                         "openwrt_rootfs_base_x86_64") ||
          absl::EndsWith(config.ap_rootfs_image(),
                         "openwrt_rootfs_base_aarch64"));
}

Result<void> CopyDirectoryFiles(const std::string& src_dir,
                                const std::string& dst_dir) {
  CF_EXPECT(EnsureDirectoryExists(dst_dir));
  const std::vector<std::string> entries =
      CF_EXPECT(DirectoryContentsPaths(src_dir));
  for (const std::string& src : entries) {
    if (DirectoryExists(src)) {
      continue;
    }
    const size_t slash = src.rfind('/');
    const std::string name =
        slash == std::string::npos ? src : src.substr(slash + 1);
    CF_EXPECTF(Copy(src, dst_dir + "/" + name), "Failed to copy {} to {}", src,
               dst_dir);
  }
  return {};
}

std::vector<ImagePartition> GetApCompositeDiskConfig(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  std::vector<ImagePartition> partitions;

  if (instance.ap_boot_flow() == APBootFlow::Grub) {
    partitions.push_back(ImagePartition{
        .label = "ap_esp",
        .image_file_path = AbsolutePath(instance.ap_esp_image_path()),
    });
  }

  partitions.push_back(ImagePartition{
      .label = "ap_rootfs",
      .image_file_path = AbsolutePath(config.ap_rootfs_image()),
  });

  if (!config.ap_overlay_image().empty()) {
    partitions.push_back(ImagePartition{
        .label = "rootfs_data",
        .image_file_path = AbsolutePath(config.ap_overlay_image()),
    });
  } else if (ShouldBuildApOverlay(config)) {
    partitions.push_back(ImagePartition{
        .label = "rootfs_data",
        .image_file_path =
            AbsolutePath(instance.PerInstancePath("ap_rootfs_data.img")),
    });
  }

  return partitions;
}

}  // namespace

Result<void> BuildOpenWrtF2fsOverlay(const std::string& staging_root,
                                     const std::string& output_path,
                                     int size_mb) {
  CF_EXPECT(CreateBlankEmptyImage(output_path, size_mb));
  CF_EXPECT_EQ(Execute({HostBinaryPath("make_f2fs"), "-U",
                        "ad4b1460-d756-4655-bb72-6734fbe906d8", "-r", "-T", "0",
                        output_path}),
               0);

  const std::string fs_config_path = output_path + ".fs_config";
  {
    std::ofstream ofs(fs_config_path, std::ios::binary | std::ios::trunc);
    CF_EXPECT(ofs.is_open(), "Failed to create " << fs_config_path);
    CF_EXPECT(WalkDirectory(
        staging_root, [&](const std::string& path) -> Result<void> {
          absl::string_view rel(path);
          CF_EXPECT(absl::ConsumePrefix(&rel, staging_root));
          if (rel.empty()) {
            return {};
          }
          struct stat st{};
          CF_EXPECT_EQ(lstat(path.c_str(), &st), 0);
          ofs << absl::StrFormat("%s 0 0 %04o\n", rel, st.st_mode & 07777);
          return {};
        }));
    CF_EXPECT(ofs.good(), "Failed to write " << fs_config_path);
  }

  auto sload_res =
      Execute({HostBinaryPath("sload.f2fs"), "-C", fs_config_path, "-T", "0",
               "-f", staging_root, "-t", "/", output_path});
  unlink(fs_config_path.c_str());
  CF_EXPECT_EQ(sload_res, 0);
  return {};
}

Result<void> BuildApRootfsDataIfNecessary(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  if (!config.ap_overlay_image().empty() || !ShouldBuildApOverlay(config)) {
    return {};
  }
  const std::string output_path =
      instance.PerInstancePath("ap_rootfs_data.img");
  if (FLAGS_resume && FileExists(output_path)) {
    return {};
  }

  const std::string staging_dir =
      instance.PerInstancePath("ap_rootfs_data_staging");
  if (DirectoryExists(staging_dir)) {
    CF_EXPECT(RecursivelyRemoveDirectory(staging_dir));
  }
  const std::string root_dir = staging_dir + "/root";
  const std::string upper_dir = root_dir + "/upper";
  const std::string apks_dir = upper_dir + "/apks";
  const std::string config_dir = upper_dir + "/etc/config";
  CF_EXPECT(EnsureDirectoryExists(apks_dir));
  CF_EXPECT(EnsureDirectoryExists(config_dir));

  const std::string arch_str =
      absl::EndsWith(config.ap_rootfs_image(), "aarch64") ? "aarch64"
                                                          : "x86_64";
  CF_EXPECT(Copy(DefaultHostArtifactsPath("etc/openwrt/shared/rc.local"),
                 upper_dir + "/etc/rc.local"));
  CF_EXPECT(CopyDirectoryFiles(
      DefaultHostArtifactsPath("etc/openwrt/shared/config"), config_dir));
  CF_EXPECT(Copy(DefaultHostArtifactsPath("etc/openwrt/" + arch_str + "/INFO"),
                 upper_dir + "/INFO"));
  CF_EXPECT(CopyDirectoryFiles(
      DefaultHostArtifactsPath("etc/openwrt/" + arch_str + "/apks"), apks_dir));
  CF_EXPECT(Symlink("2", root_dir + "/.fs_state"));

  CF_EXPECT(BuildOpenWrtF2fsOverlay(root_dir, output_path));

  CF_EXPECT(RecursivelyRemoveDirectory(staging_dir));
  return {};
}

DiskBuilder ApCompositeDiskBuilder(
    const CuttlefishConfig& config,
    const CuttlefishConfig::InstanceSpecific& instance) {
  return DiskBuilder()
      .ReadOnly(FLAGS_use_overlay)
      .Partitions(GetApCompositeDiskConfig(config, instance))
      .VmmSupportsCompositeDisks(VmManagerIsCrosvm(config))
      .CrosvmPath(instance.crosvm_binary())
      .ConfigPath(instance.PerInstancePath("ap_composite_disk_config.txt"))
      .HeaderPath(instance.PerInstancePath("ap_composite_gpt_header.img"))
      .FooterPath(instance.PerInstancePath("ap_composite_gpt_footer.img"))
      .CompositeDiskPath(instance.ap_composite_disk_path())
      .ResumeIfPossible(FLAGS_resume);
}

}  // namespace cuttlefish
