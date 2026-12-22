//
// Copyright (C) 2019 The Android Open Source Project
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

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <iostream>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "gflags/gflags.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/common/libs/utils/known_paths.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/is_directory_empty.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/commands/assemble_cvd/android_build/android_build.h"
#include "cuttlefish/host/commands/assemble_cvd/android_build/android_builds.h"
#include "cuttlefish/host/commands/assemble_cvd/android_build/find_builds.h"
#include "cuttlefish/host/commands/assemble_cvd/assemble_cvd_flags.h"
#include "cuttlefish/host/commands/assemble_cvd/clean.h"
#include "cuttlefish/host/commands/assemble_cvd/create_dynamic_disk_files.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/ap_composite_disk.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/chromeos_state.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/factory_reset_protected.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/image_file.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/metadata_image.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/misc_image.h"
#include "cuttlefish/host/commands/assemble_cvd/disk/os_composite_disk.h"
#include "cuttlefish/host/commands/assemble_cvd/disk_builder.h"
#include "cuttlefish/host/commands/assemble_cvd/flags.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/boot_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/initramfs_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/kernel_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/super_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/touchpad.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vendor_boot_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/vm_manager.h"
#include "cuttlefish/host/commands/assemble_cvd/flags_defaults.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/commands/assemble_cvd/instance_image_files.h"
#include "cuttlefish/host/commands/assemble_cvd/required_directories.h"
#include "cuttlefish/host/commands/assemble_cvd/resolve_instance_files.h"
#include "cuttlefish/host/libs/command_util/snapshot_utils.h"
#include "cuttlefish/host/libs/config/adb/adb_config.h"
#include "cuttlefish/host/libs/config/adb/adb_config_fragment.h"
#include "cuttlefish/host/libs/config/adb/adb_flags.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/apply_config_flags.h"
#include "cuttlefish/host/libs/config/args_with_applied_config.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/config_fragment.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/custom_action_config.h"
#include "cuttlefish/host/libs/config/custom_action_flags.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/defaults/defaults.h"
#include "cuttlefish/host/libs/config/display.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_config_fragment.h"
#include "cuttlefish/host/libs/config/fastboot/fastboot_flags.h"
#include "cuttlefish/host/libs/config/fetcher_configs.h"
#include "cuttlefish/host/libs/config/instance_nums.h"
#include "cuttlefish/host/libs/config/log_string_to_dir.h"
#include "cuttlefish/host/libs/config/media.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/posix/remove.h"
#include "cuttlefish/posix/rename.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/pretty/vector.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

std::string GetLegacyConfigFilePath(const CuttlefishConfig& config) {
  return config.ForDefaultInstance().PerInstancePath("cuttlefish_config.json");
}

Result<void> SaveConfig(const CuttlefishConfig& tmp_config_obj) {
  auto config_file = GetConfigFilePath(tmp_config_obj);
  auto config_link = GetGlobalConfigFileLink();
  // Save the config object before starting any host process
  CF_EXPECTF(tmp_config_obj.SaveToFile(config_file), "Failed to save to \"{}\"",
             config_file);
  auto legacy_config_file = GetLegacyConfigFilePath(tmp_config_obj);
  CF_EXPECTF(tmp_config_obj.SaveToFile(legacy_config_file),
             "Failed to save to \"{}\"", legacy_config_file);

  setenv(kCuttlefishConfigEnvVarName, config_file.c_str(), true);
  // TODO(schuffelen): Find alternative for host-sandboxing mode
  if (!InSandbox()) {
    CF_EXPECT(Symlink(config_file, config_link));
  }

  return {};
}

struct TemporaryPathDeleter {
  void operator()(std::string* path) const {
    unlink(path->c_str());
    delete path;
  }
};

using TemporaryPath = std::unique_ptr<std::string, TemporaryPathDeleter>;

class InitialLog {
 public:
  InitialLog() = default;

  static Result<InitialLog> AppendTo(std::string file) {
    SharedFD fd = CF_EXPECT(Fd::Open(file, O_WRONLY | O_APPEND));
    return InitialLog(std::move(fd), std::move(file), TemporaryPath());
  }

  static Result<InitialLog> InDirectory(const std::string& dir) {
    auto [fd, path] = CF_EXPECT(
        Fd::Mkostemp(dir + "/assemble_cvd.log.", O_CLOEXEC | O_APPEND));
    return InitialLog(std::move(fd), "",
                      TemporaryPath(new std::string(std::move(path))));
  }

  const SharedFD& fd() const { return fd_; }

  Result<void> Persist(const std::string& final_path) const {
    if (temporary_) {
      CF_EXPECT(Rename(*temporary_, final_path));
    } else if (!existing_.empty()) {
      CF_EXPECTF(link(existing_.c_str(), final_path.c_str()) == 0,
                 "link(\"{}\", \"{}\") failed: {}", existing_, final_path,
                 StrError(errno));
    }
    return {};
  }

 private:
  InitialLog(SharedFD fd, std::string existing, TemporaryPath temporary)
      : fd_(std::move(fd)),
        existing_(std::move(existing)),
        temporary_(std::move(temporary)) {}

  SharedFD fd_;
  std::string existing_;
  TemporaryPath temporary_;
};

Result<void> CreateLegacySymlinks(
    const CuttlefishConfig::InstanceSpecific& instance,
    const CuttlefishConfig::EnvironmentSpecific& environment) {
  std::string log_files[] = {kLogNameKernel,           kLogNameLauncher,
                             kLogNameLogcat,           kLogNameMetrics,
                             kLogNameModemSimulator,   kLogNameCrosvmOpenWrt,
                             kLogNameCrosvmOpenWrtBoot};
  for (const auto& log_file : log_files) {
    auto symlink_location = instance.PerInstancePath(log_file);
    auto log_target = "logs/" + log_file;  // Relative path
    if (FileExists(symlink_location, /* follow_symlinks */ false)) {
      CF_EXPECTF(RemoveFile(symlink_location), "Failed to remove symlink {}",
                 symlink_location);
    }
    CF_EXPECT(Symlink(log_target, symlink_location));
  }

  std::stringstream legacy_instance_path_stream;
  legacy_instance_path_stream << FLAGS_instance_dir;
  if (gflags::GetCommandLineFlagInfoOrDie("instance_dir").is_default) {
    legacy_instance_path_stream << "_runtime";
  }
  legacy_instance_path_stream << "." << instance.id();
  auto legacy_instance_path = legacy_instance_path_stream.str();

  if (DirectoryExists(legacy_instance_path, /* follow_symlinks */ false)) {
    CF_EXPECT(RecursivelyRemoveDirectory(legacy_instance_path));
  } else if (FileExists(legacy_instance_path, /* follow_symlinks */ false)) {
    CF_EXPECTF(RemoveFile(legacy_instance_path),
               "Failed to remove instance_dir symlink {}",
               legacy_instance_path);
  }
  // TODO(schuffelen): Find alternative for host-sandboxing mode
  if (!InSandbox()) {
    CF_EXPECT(Symlink(instance.instance_dir(), legacy_instance_path));
  }

  const auto mac80211_uds_name = "vhost_user_mac80211";

  const auto mac80211_uds_path =
      environment.PerEnvironmentUdsPath(mac80211_uds_name);
  const auto legacy_mac80211_uds_path =
      instance.PerInstanceInternalPath(mac80211_uds_name);

  CF_EXPECT(Symlink(mac80211_uds_path, legacy_mac80211_uds_path));

  return {};
}

Result<void> RestoreHostFiles(const std::string& cuttlefish_root_dir,
                              const std::string& snapshot_dir_path) {
  const auto meta_json_path = SnapshotMetaJsonPath(snapshot_dir_path);

  auto guest_snapshot_dirs =
      CF_EXPECT(GuestSnapshotDirectories(snapshot_dir_path));
  auto filter_guest_dir =
      [&guest_snapshot_dirs](const std::string& src_dir) -> bool {
    if (absl::EndsWith(src_dir, "logs") &&
        Contains(guest_snapshot_dirs, src_dir)) {
      return false;
    }
    return !Contains(guest_snapshot_dirs, src_dir);
  };
  // cp -r snapshot_dir_path HOME
  CF_EXPECT(CopyDirectoryRecursively(snapshot_dir_path, cuttlefish_root_dir,
                                     /* delete destination first */ false,
                                     filter_guest_dir));

  return {};
}

Result<std::set<std::string>> PreservingOnResume(
    const bool creating_os_disk, const int modem_simulator_count) {
  const auto snapshot_path = FLAGS_snapshot_path;
  const bool resume_requested = FLAGS_resume || !snapshot_path.empty();
  if (!resume_requested) {
    if (InSandbox()) {
      return {{kLogNameLauncher}};
    } else {
      return {};
    }
  }
  CF_EXPECT(snapshot_path.empty() || !creating_os_disk,
            "Restoring from snapshot requires not creating OS disks");
  if (creating_os_disk) {
    // not snapshot restore, must be --resume
    VLOG(0) << "Trying to resume previous session, but base images have "
               "changed.  Wiping overlay files.";
    if (InSandbox()) {
      return {{kLogNameLauncher}};
    } else {
      return {};
    }
  }

  // either --resume && !creating_os_disk, or restoring from a snapshot
  std::set<std::string> preserving;
  preserving.insert("overlay.img");
  preserving.insert("ap_composite.img");
  preserving.insert("ap_composite_disk_config.txt");
  preserving.insert("ap_composite_gpt_footer.img");
  preserving.insert("ap_composite_gpt_header.img");
  preserving.insert("ap_overlay.img");
  preserving.insert("metadata");
  preserving.insert("misc");
  preserving.insert("os_composite_disk_config.txt");
  preserving.insert("os_composite_gpt_header.img");
  preserving.insert("os_composite_gpt_footer.img");
  preserving.insert("os_composite.img");
  preserving.insert("os_vbmeta.img");
  preserving.insert("sdcard.img");
  preserving.insert("sdcard_overlay.img");
  preserving.insert("boot_repacked.img");
  preserving.insert("vendor_dlkm_repacked.img");
  preserving.insert("vendor_boot_repacked.img");
  preserving.insert("access-kregistry");
  preserving.insert("hwcomposer-pmem");
  preserving.insert("NVChip");
  preserving.insert("gatekeeper_secure");
  preserving.insert("gatekeeper_insecure");
  preserving.insert("keymint_secure_deletion_data");
  preserving.insert("weaver_storage.json");
  preserving.insert("modem_nvram.json");
  preserving.insert("recording");
  preserving.insert("persistent_composite_disk_config.txt");
  preserving.insert("persistent_composite_gpt_header.img");
  preserving.insert("persistent_composite_gpt_footer.img");
  preserving.insert("persistent_composite.img");
  preserving.insert("persistent_composite_overlay.img");
  preserving.insert("pflash.img");
  preserving.insert("uboot_env.img");
  preserving.insert(FactoryResetProtectedImage::FileName());
  preserving.insert(absl::StrCat(MiscImage::kName, ".img"));
  preserving.insert("vmmtruststore.img");
  preserving.insert(absl::StrCat(MetadataImage::kName, ".img"));
  preserving.insert("userdata.img");
  preserving.insert("persistent_vbmeta.img");
  preserving.insert("oemlock_secure");
  preserving.insert("oemlock_insecure");
  preserving.insert(kTi50DirName);
  // Preserve logs if restoring from a snapshot.
  if (!snapshot_path.empty()) {
    preserving.insert(kLogNameKernel);
    preserving.insert(kLogNameLauncher);
    preserving.insert(kLogNameLogcat);
    preserving.insert(kLogNameModemSimulator);
    preserving.insert(kLogNameCrosvmOpenWrt);
    preserving.insert(kLogNameCrosvmOpenWrtBoot);
    preserving.insert(kLogNameMetrics);
  }
  if (InSandbox()) {
    preserving.insert(kLogNameLauncher);  // Created before `assemble_cvd` runs
  }
  for (int i = 0; i < modem_simulator_count; i++) {
    std::stringstream ss;
    ss << "iccprofile_for_sim" << i << ".xml";
    preserving.insert(ss.str());
  }
  return preserving;
}

InitialLog SetLogger(std::string runtime_dir_parent) {
  Result<InitialLog> log_file;
  if (InSandbox()) {
    log_file = InitialLog::AppendTo(absl::StrCat(
        runtime_dir_parent, "/instances/cvd-1/logs/", kLogNameLauncher));
  } else {
    while (runtime_dir_parent[runtime_dir_parent.size() - 1] == '/') {
      runtime_dir_parent =
          runtime_dir_parent.substr(0, FLAGS_instance_dir.rfind('/'));
    }
    runtime_dir_parent =
        runtime_dir_parent.substr(0, FLAGS_instance_dir.rfind('/'));
    log_file = InitialLog::InDirectory(runtime_dir_parent);
  }
  if (!log_file.has_value()) {
    LOG(ERROR) << "Could not open initial log file: " << log_file.error();
    return InitialLog();
  }
  std::vector<SeverityTarget> log_destinations = {
      SeverityTarget::FromFd(SharedFD::Dup(2), MetadataLevel::ONLY_MESSAGE,
                             ConsoleSeverity()),
      SeverityTarget::FromFd(log_file->fd(), MetadataLevel::FULL,
                             LogFileSeverity()),

  };
  SetLoggers(std::move(log_destinations), "");
  return std::move(*log_file);
}

Result<const CuttlefishConfig*> InitFilesystemAndCreateConfig(
    FetcherConfigs fetcher_configs,
    const std::vector<GuestConfig>& guest_configs,
    const std::vector<const ConfigFragment*>& fragments, const InitialLog& log,
    const BootImageFlag& boot_image, const InitramfsPathFlag& initramfs_path,
    const KernelPathFlag& kernel_path, const SuperImageFlag& super_image,
    const SystemImageDirFlag& system_image_dir,
    const VendorBootImageFlag& vendor_boot_image,
    const VmManagerFlag& vm_manager_flag, const Defaults& defaults,
    const std::vector<CuttlefishConfig::DisplayConfig>& display_configs,
    const std::vector<std::vector<CuttlefishConfig::DisplayConfig>>&
        preset_display_configs,
    const std::vector<std::vector<CuttlefishConfig::MediaConfig>>&
        media_configs,
    const std::vector<CuttlefishConfig::TouchpadConfig>& touchpad_configs,
    const std::vector<std::vector<CuttlefishConfig::TouchpadConfig>>&
        preset_touchpad_configs,
    const ArgsWithAppliedConfig& applied_args, AndroidBuilds& android_builds) {
  {
    // The config object is created here, but only exists in memory until the
    // SaveConfig line below. Don't launch cuttlefish subprocesses between these
    // two operations, as those will assume they can read the config object from
    // disk.
    auto config = CF_EXPECT(
        InitializeCuttlefishConfiguration(
            FLAGS_instance_dir, guest_configs, fragments, fetcher_configs,
            boot_image, initramfs_path, kernel_path, super_image,
            system_image_dir, vendor_boot_image, vm_manager_flag, defaults,
            display_configs, preset_display_configs, media_configs,
            touchpad_configs, preset_touchpad_configs, applied_args),
        "cuttlefish configuration initialization failed");

    const std::string snapshot_path = FLAGS_snapshot_path;
    if (!snapshot_path.empty()) {
      CF_EXPECT(RestoreHostFiles(config.root_dir(), snapshot_path));

      // Add a delimiter to each log file so that we can clearly tell what
      // happened before vs after the restore.
      static constexpr absl::string_view kSnapshotDelimiter =
          "\n\n\n"
          "============ SNAPSHOT RESTORE POINT ============\n"
          "Lines above are pre-snapshot.\n"
          "Lines below are post-restore.\n"
          "================================================\n"
          "\n\n\n";
      for (const CuttlefishConfig::InstanceSpecific& ins : config.Instances()) {
        const std::vector<std::string> log_files =
            CF_EXPECT(DirectoryContents(ins.PerInstanceLogPath("")));
        for (const absl::string_view filename : log_files) {
          const std::string path = ins.PerInstanceLogPath(filename);
          Fd fd = CF_EXPECT(Fd::Open(path, O_WRONLY | O_APPEND));
          CF_EXPECT(WriteExact(fd, kSnapshotDelimiter));
        }
      }
    }

    // take the max value of modem_simulator_instance_number in each instance
    // which is used for preserving/deleting iccprofile_for_simX.xml files
    int modem_simulator_count = 0;
    for (const auto& instance : config.Instances()) {
      if (instance.modem_simulator_instance_number() > modem_simulator_count) {
        modem_simulator_count = instance.modem_simulator_instance_number();
      }
    }

    bool creating_os_disk = false;
    size_t index = 0;
    if (snapshot_path.empty()) {
      // if any device needs to rebuild its composite disk,
      // then don't preserve any files and delete everything.

      std::vector<std::vector<std::unique_ptr<ImageFile>>> image_files =
          InstanceImageFiles(config, boot_image);

      for (const auto& instance : config.Instances()) {
        CF_EXPECT_LE(index, image_files.size());
        const std::vector<std::unique_ptr<ImageFile>>& instance_image_files =
            image_files[index];

        std::optional<ChromeOsStateImage> chrome_os_state =
            CF_EXPECT(ChromeOsStateImage::Reuse(instance));
        Result<DiskBuilder> os_builder = OsCompositeDiskBuilder(
            config, instance, chrome_os_state, instance_image_files,
            android_builds.ForIndex(index), system_image_dir);
        if (!os_builder.has_value()) {
          creating_os_disk = true;
        } else {
          creating_os_disk |= CF_EXPECT(os_builder->WillRebuildCompositeDisk());
        }
        if (instance.ap_boot_flow() != APBootFlow::None) {
          auto ap_builder = ApCompositeDiskBuilder(config, instance);
          creating_os_disk |= CF_EXPECT(ap_builder.WillRebuildCompositeDisk());
        }
        index++;
      }
      // TODO(schuffelen): Add smarter decision for when to delete runtime
      // files. Files like NVChip are tightly bound to Android keymint and
      // should be deleted when userdata is reset. However if the user has ever
      // run without the overlay, then we want to keep this until userdata.img
      // was externally replaced.
      creating_os_disk &= FLAGS_use_overlay;

      // Never silently wipe a device that already holds user data. A
      // deliberate reset is still possible with `cvd powerwash` or
      // --resume=false.
      if (creating_os_disk && FLAGS_resume) {
        for (const auto& instance : config.Instances()) {
          const std::string overlay = instance.PerInstancePath("overlay.img");
          CF_EXPECTF(!FileHasContent(overlay),
                     "Refusing to start: the disk inputs for '{}' changed "
                     "since the last run, and resuming would wipe the "
                     "existing user data in '{}'. Nothing was deleted. Use "
                     "`cvd powerwash` or --resume=false to reset this device "
                     "deliberately.",
                     instance.instance_dir(), overlay);
        }
      }
    }

    std::set<std::string> preserving =
        CF_EXPECT(PreservingOnResume(creating_os_disk, modem_simulator_count),
                  "Error in Preserving set calculation.");
    auto instance_dirs = config.instance_dirs();
    auto environment_dirs = config.environment_dirs();
    std::vector<std::string> clean_dirs;
    clean_dirs.push_back(config.assembly_dir());
    clean_dirs.insert(clean_dirs.end(), instance_dirs.begin(),
                      instance_dirs.end());
    clean_dirs.insert(clean_dirs.end(), environment_dirs.begin(),
                      environment_dirs.end());
    CF_EXPECT(CleanPriorFiles(preserving, clean_dirs),
              "Failed to clean prior files");

    CF_TRACE("SetupDirectories");

    std::string default_group = "cvdnetwork";
    const mode_t default_mode = S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH;

    for (const std::string& dir : RequiredDirectories(config)) {
      CF_EXPECT(EnsureDirectoryExists(dir, default_mode, default_group));
    }

    index = 0;
    for (const CuttlefishConfig::InstanceSpecific& instance :
         config.Instances()) {
      AndroidBuild& build = android_builds.ForIndex(index);
      CF_EXPECT(build.SetExtractDir(instance.instance_dir()));
      index++;
    }

    if (!snapshot_path.empty()) {
      CF_EXPECT(Fd::Creat(config.AssemblyPath("restore"), 0660));
    }

    auto environment =
        const_cast<const CuttlefishConfig&>(config).ForDefaultEnvironment();
    VLOG(0) << "Path for instance UDS: " << config.instances_uds_dir();

    for (const auto& instance : config.Instances()) {
      std::string vsock_dir = fmt::format("{}/vsock_{}_{}", TempDir(),
                                          instance.vsock_guest_cid(), getuid());
      if (DirectoryExists(vsock_dir, /* follow_symlinks */ false) &&
          !CF_EXPECT(IsDirectoryEmpty(vsock_dir))) {
        CF_EXPECT(RecursivelyRemoveDirectory(vsock_dir));
      }
      CF_EXPECT(EnsureDirectoryExists(vsock_dir, default_mode, default_group));

      // TODO(schuffelen): Move this code somewhere better
      CF_EXPECT(CreateLegacySymlinks(instance, environment));
    }

    Result<void> persisted =
        log.Persist(config.AssemblyPath(kLogNameAssembleCvd));
    if (!persisted.has_value()) {
      LOG(ERROR) << "Unable to persist assemble_cvd log: " << persisted.error();
    }

    CF_EXPECT(SaveConfig(config), "Failed to initialize configuration");
  }

  // Do this early so that the config object is ready for anything that needs
  // it
  auto config = CuttlefishConfig::Get();
  CF_EXPECT(config != nullptr, "Failed to obtain config singleton");

  if (DirectoryExists(FLAGS_assembly_dir, /* follow_symlinks */ false)) {
    CF_EXPECT(RecursivelyRemoveDirectory(FLAGS_assembly_dir));
  } else if (FileExists(FLAGS_assembly_dir, /* follow_symlinks */ false)) {
    CF_EXPECTF(RemoveFile(FLAGS_assembly_dir), "Failed to remove file {}",
               FLAGS_assembly_dir);
  }
  // TODO(schuffelen): Find alternative for host-sandboxing mode
  if (!InSandbox()) {
    CF_EXPECT(Symlink(config->assembly_dir(), FLAGS_assembly_dir));
  }

  std::string first_instance = config->Instances()[0].instance_dir();
  std::string double_legacy_instance_dir = FLAGS_instance_dir + "_runtime";
  if (FileExists(double_legacy_instance_dir, /* follow_symlinks */ false)) {
    CF_EXPECTF(RemoveFile(double_legacy_instance_dir),
               "Failed to remove symlink {}", double_legacy_instance_dir);
  }
  // TODO(schuffelen): Find alternative for host-sandboxing mode
  if (!InSandbox()) {
    CF_EXPECT(Symlink(first_instance, double_legacy_instance_dir));
  }

  CF_EXPECT(LogStringToDir(config->Instances()[0], kLogNameBuildInfo,
                           absl::StrCat(Pretty(android_builds))));

  CF_EXPECT(CreateDynamicDiskFiles(fetcher_configs, *config, android_builds,
                                   boot_image, system_image_dir));

  return config;
}

Result<void> VerifyConditionsOnSnapshotRestore(
    const std::string& snapshot_path) {
  if (snapshot_path.empty()) {
    return {};
  }
  const std::string instance_dir(FLAGS_instance_dir);
  const std::string assembly_dir(FLAGS_assembly_dir);
  CF_EXPECT(snapshot_path.empty() || FLAGS_resume,
            "--resume must be true when restoring from snapshot.");
  CF_EXPECT_EQ(instance_dir, CF_DEFAULTS_INSTANCE_DIR,
               "--snapshot_path does not allow customizing --instance_dir");
  CF_EXPECT_EQ(assembly_dir, CF_DEFAULTS_ASSEMBLY_DIR,
               "--snapshot_path does not allow customizing --assembly_dir");

  // We can't change the instance num as part of restore, so error early if it
  // doesn't match.
  const auto meta_json = CF_EXPECT(LoadMetaJson(snapshot_path));
  CF_EXPECT(meta_json.isMember(kGuestSnapshotField),
            "Snapshot meta json missing guest_snapshot field.");
  const auto& guest_snapshot = meta_json[kGuestSnapshotField];
  CF_EXPECT_EQ(guest_snapshot.size(), 1,
               "Snapshot must contain exactly one instance");
  const std::vector<int> target_nums =
      CF_EXPECT(InstanceNumsCalculator().FromGlobalGflags().Calculate());
  CF_EXPECT_EQ(target_nums.size(), 1,
               "Restoring multiple instances is not supported");
  const std::string snapshot_num = guest_snapshot.getMemberNames()[0];
  const std::string target_num = std::to_string(target_nums[0]);
  CF_EXPECT_EQ(target_num, snapshot_num,
               "Requested instance num does not match snapshot");
  return {};
}

struct AssembleCvdNonGflags {
  AdbConfig adb;
  FastbootConfig fastboot;
  CustomActionConfig custom_actions;
  std::vector<CuttlefishConfig::DisplayConfig> displays;
  std::vector<std::vector<CuttlefishConfig::DisplayConfig>> preset_displays;
  std::vector<std::vector<CuttlefishConfig::MediaConfig>> media;
  std::vector<CuttlefishConfig::TouchpadConfig> touchpads;
  std::vector<std::vector<CuttlefishConfig::TouchpadConfig>> preset_touchpads;
};

Result<AssembleCvdNonGflags> ParseNonGflags(
    ArgsWithAppliedConfig& applied_args) {
  std::vector<std::string>& args = applied_args.Args();
  AssembleCvdNonGflags result;
  result.adb = CF_EXPECT(ParseAdbFlags(args));
  result.fastboot = CF_EXPECT(ParseFastbootFlags(args));
  result.custom_actions = CF_EXPECT(ParseCustomActionFlags(args));
  result.displays = CF_EXPECT(ParseDisplayConfigsFromArgs(args));
  const std::vector<int32_t> instance_nums =
      CF_EXPECT(InstanceNumsCalculator().FromFlags(args).Calculate());
  result.media =
      CF_EXPECT(ParseMediaConfigsFromArgs(args, instance_nums.size()));
  result.touchpads = CF_EXPECT(ParseTouchpadConfigsFromArgs(args));

  const std::vector<std::vector<std::string>> per_instance_preset_args =
      applied_args.PerInstancePresetArgs();
  result.preset_displays.reserve(per_instance_preset_args.size());
  result.preset_touchpads.reserve(per_instance_preset_args.size());
  for (const std::vector<std::string>& instance_args :
       per_instance_preset_args) {
    std::vector<std::string> args_copy = instance_args;
    result.preset_displays.push_back(
        CF_EXPECT(ParseDisplayConfigsFromArgs(args_copy)));
    result.preset_touchpads.push_back(
        CF_EXPECT(ParseTouchpadConfigsFromArgs(args_copy)));
    CF_EXPECTF(args_copy.empty(), "Unhandled per-instance preset args: [{}]",
               absl::StrJoin(args_copy, ", "));
  }
  return result;
}

std::string XmlEscape(const std::string& s) {
  return absl::StrReplaceAll(s, {{"<", "&lt;"}, {">", "&gt;"}});
}

void WriteGflagsHelpXml(std::ostream& out) {
  // Lifted from external/gflags/src/gflags_reporting.cc:ShowXMLOfFlags
  std::vector<gflags::CommandLineFlagInfo> flags;
  gflags::GetAllFlags(&flags);
  for (const gflags::CommandLineFlagInfo& flag : flags) {
    // From external/gflags/src/gflags_reporting.cc:DescribeOneFlagInXML
    out << "<flag>\n";
    out << "  <file>" << XmlEscape(flag.filename) << "</file>\n";
    out << "  <name>" << XmlEscape(flag.name) << "</name>\n";
    out << "  <meaning>" << XmlEscape(flag.description) << "</meaning>\n";
    out << "  <default>" << XmlEscape(flag.default_value) << "</default>\n";
    out << "  <current>" << XmlEscape(flag.current_value) << "</current>\n";
    out << "  <type>" << XmlEscape(flag.type) << "</type>\n";
    out << "</flag>\n";
  }
}

void WriteHelpXml(const ArgsWithAppliedConfig& applied_args,
                  const AssembleCvdNonGflags& non_gflags, std::ostream& out) {
  // Lifted from external/gflags/src/gflags_reporting.cc:ShowXMLOfFlags
  out << "<?xml version=\"1.0\"?>\n";
  out << "<AllFlags>\n";
  out << "  <program>program</program>\n";
  out << "  <usage>usage</usage>\n";
  WriteConfigFlagHelpXml(applied_args, out);
  WriteGflagsHelpXml(out);
  WriteAdbFlagsHelpXml(non_gflags.adb, out);
  WriteCustomActionFlagsHelpXml(out);
  WriteDisplayFlagsHelpXml(out);
  WriteFastbootFlagsHelpXml(non_gflags.fastboot, out);
  WriteMediaFlagsHelpXml(out);
  WriteTouchpadFlagsHelpXml(out);
  out << "</AllFlags>";
}

}  // namespace

Result<int> AssembleCvdMain(int argc, char** argv) {
  InitialLog log = SetLogger(AbsolutePath(FLAGS_instance_dir));
  VLOG(0) << "received flags: "
          << absl::StrJoin(std::vector<std::string>(argv + 1, argv + argc),
                           " ");

  CF_TRACE("AssembleCvd");

  std::vector<std::string> args(argv + 1, argv + argc);

  bool help = false;
  std::string help_str;
  bool helpxml = false;

  std::vector<Flag> help_flags = {
      GflagsCompatFlag("help", help),
      GflagsCompatFlag("helpfull", help),
      GflagsCompatFlag("helpshort", help),
      GflagsCompatFlag("helpmatch", help_str),
      GflagsCompatFlag("helpon", help_str),
      GflagsCompatFlag("helppackage", help_str),
      GflagsCompatFlag("helpxml", helpxml),
  };
  CF_EXPECT(ConsumeFlags(help_flags, args), "Failed to process help flags");

  {
    std::string process_name = "assemble_cvd";
    std::vector<char*> pseudo_argv = {process_name.data()};
    for (auto& arg : args) {
      pseudo_argv.push_back(arg.data());
    }
    int argc = pseudo_argv.size();
    auto argv = pseudo_argv.data();
    gflags::AllowCommandLineReparsing();  // Support future non-gflags flags
    gflags::ParseCommandLineNonHelpFlags(&argc, &argv,
                                         /* remove_flags */ false);
  }

  SystemImageDirFlag system_image_dir =
      CF_EXPECT(SystemImageDirFlag::FromGlobalGflags());

  FetcherConfigs fetcher_configs =
      FetcherConfigs::ReadFromDirectories(system_image_dir.AsVector());

  InitramfsPathFlag initramfs_path =
      InitramfsPathFlag::FromGlobalGflags(fetcher_configs);
  KernelPathFlag kernel_path =
      KernelPathFlag::FromGlobalGflags(fetcher_configs);

  SuperImageFlag super_image =
      SuperImageFlag::FromGlobalGflags(system_image_dir);

  VendorBootImageFlag vendor_boot_image =
      VendorBootImageFlag::FromGlobalGflags(system_image_dir);

  ArgsWithAppliedConfig applied_args =
      CF_EXPECT(ApplyConfigFlags(system_image_dir, std::move(args)));
  AssembleCvdNonGflags non_gflags = CF_EXPECT(ParseNonGflags(applied_args));

  if (help || !help_str.empty()) {
    CF_TRACE("Help");
    LOG(WARNING) << "TODO(schuffelen): Implement `--help` for assemble_cvd.";
    LOG(WARNING) << "In the meantime, call `launch_cvd --help`";
    return 1;
  } else if (helpxml) {
    CF_TRACE("Help");
    WriteHelpXml(applied_args, non_gflags, std::cout);
    return 1;  // For parity with gflags
  }

  AndroidBuilds android_builds =
      CF_EXPECT(FindAndroidBuilds(system_image_dir, fetcher_configs));

  VLOG(0) << android_builds;

  BootImageFlag boot_image =
      CF_EXPECT(BootImageFlag::FromGlobalGflags(android_builds));

  CF_EXPECT(VerifyConditionsOnSnapshotRestore(FLAGS_snapshot_path),
            "The conditions for --snapshot_path=<dir> do not meet.");

  // TODO(schuffelen): Put in "unknown flag" guards after gflags is removed.
  // gflags either consumes all arguments that start with - or leaves all of
  // them in place, and either errors out on unknown flags or accepts any flags.

  CF_EXPECT(
      ResolveInstanceFiles(boot_image, initramfs_path, kernel_path, super_image,
                           system_image_dir, vendor_boot_image),
      "Failed to resolve instance files");
  // Depends on ResolveInstanceFiles to set flag globals
  std::vector<GuestConfig> guest_configs =
      CF_EXPECT(ReadGuestConfig(boot_image, kernel_path, system_image_dir));

  VLOG(0) << "Guest configs: " << Pretty(guest_configs);

  VmManagerFlag vm_manager_flag =
      CF_EXPECT(VmManagerFlag::FromGlobalGflags(guest_configs));

  CF_EXPECT(
      SetFlagDefaultsForVmm(guest_configs, system_image_dir, vm_manager_flag));

  Result<Defaults> defaults = GetFlagDefaultsFromConfig();
  if (!defaults.has_value()) {
    LOG(FATAL) << "assemble_cvd: Couldn't get flag defaults from config; "
                  "aborting: "
               << defaults.error().Message();
  }
  const AdbConfigFragment adb_fragment(non_gflags.adb);
  const FastbootConfigFragment fastboot_fragment(non_gflags.fastboot);
  const std::vector<const ConfigFragment*> fragments = {
      &adb_fragment,
      &fastboot_fragment,
      &non_gflags.custom_actions,
  };
  const CuttlefishConfig* config = CF_EXPECT(
      InitFilesystemAndCreateConfig(
          std::move(fetcher_configs), guest_configs, fragments, log, boot_image,
          initramfs_path, kernel_path, super_image, system_image_dir,
          vendor_boot_image, vm_manager_flag, *defaults, non_gflags.displays,
          non_gflags.preset_displays, non_gflags.media, non_gflags.touchpads,
          non_gflags.preset_touchpads, applied_args, android_builds),
      "Failed to create config");

  std::cout << GetConfigFilePath(*config) << "\n";
  std::cout << std::flush;

  return 0;
}

}  // namespace cuttlefish

int main(int argc, char** argv) {
  auto res = cuttlefish::AssembleCvdMain(argc, argv);
  if (res.has_value()) {
    return *res;
  }
  LOG(ERROR) << "assemble_cvd failed: \n" << res.error();
  abort();
}
