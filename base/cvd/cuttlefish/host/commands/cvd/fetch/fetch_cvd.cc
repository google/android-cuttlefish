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

#include "cuttlefish/host/commands/cvd/fetch/fetch_cvd.h"

#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "google/protobuf/text_format.h"

#include "cuttlefish/common/libs/utils/archive.h"
#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/commands/cvd/fetch/build_strings.h"
#include "cuttlefish/host/commands/cvd/fetch/builds.h"
#include "cuttlefish/host/commands/cvd/fetch/download_flags.h"
#include "cuttlefish/host/commands/cvd/fetch/downloaders.h"
#include "cuttlefish/host/commands/cvd/fetch/fetch_context.h"
#include "cuttlefish/host/commands/cvd/fetch/fetch_cvd_parser.h"
#include "cuttlefish/host/commands/cvd/fetch/fetch_tracer.h"
#include "cuttlefish/host/commands/cvd/fetch/host_package.h"
#include "cuttlefish/host/commands/cvd/fetch/host_tools_target.h"
#include "cuttlefish/host/commands/cvd/fetch/symlink_host_package.h"
#include "cuttlefish/host/commands/cvd/fetch/target_directories.h"
#include "cuttlefish/host/commands/cvd/utils/common.h"
#include "cuttlefish/host/libs/config/fetcher_config.h"
#include "cuttlefish/host/libs/config/file_source.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/android_build_string.h"
#include "cuttlefish/host/libs/web/build_api.h"
#include "cuttlefish/host/libs/web/chrome_os_build_string.h"
#include "cuttlefish/host/libs/web/luci_build_api.h"
#include "cuttlefish/host/libs/web/url_namespace.h"
#include "cuttlefish/host/libs/zip/libzip_cc/archive.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/io/string.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

bool IsSignedBuild(const Build& build) {
  if (!std::holds_alternative<DeviceBuild>(build)) {
    return false;
  }
  const auto& device_build = std::get<DeviceBuild>(build);
  return device_build.is_signed;
}

constexpr mode_t kRwxAllMode = S_IRWXU | S_IRWXG | S_IRWXO;

struct Target {
  BuildStrings build_strings;
  DownloadFlags download_flags;
  TargetDirectories directories;
  Builds builds;
};

bool ShouldAppendSubdirectory(const FetchFlags& flags) {
  return flags.vector_flags.NumberOfBuilds().value_or(1) > 1 ||
         !flags.vector_flags.target_subdirectory.empty();
}

std::vector<Target> GetFetchTargets(const FetchFlags& flags,
                                    const bool append_subdirectory) {
  std::vector<Target> result(flags.vector_flags.NumberOfBuilds().value_or(1));
  for (size_t i = 0; i < result.size(); ++i) {
    result[i] = Target{
        .build_strings = BuildStrings::Create(flags.vector_flags, i),
        .download_flags = DownloadFlags::Create(flags.vector_flags, i),
        .directories = TargetDirectories::Create(
            flags.target_directory, flags.vector_flags.target_subdirectory, i,
            append_subdirectory),
    };
  }
  return result;
}

Result<void> EnsureDirectoriesExist(const std::string& host_tools_directory,
                                    const std::string& cache_base_path,
                                    const std::vector<Target>& targets) {
  CF_TRACE("EnsureDirectoriesExist");

  CF_EXPECT(EnsureDirectoryExists(host_tools_directory));
  CF_EXPECT(EnsureDirectoryExists(cache_base_path));
  for (const auto& target : targets) {
    CF_EXPECT(EnsureDirectoryExists(target.directories.root, kRwxAllMode));
    CF_EXPECT(EnsureDirectoryExists(target.directories.otatools, kRwxAllMode));
    CF_EXPECT(
        EnsureDirectoryExists(target.directories.test_suites, kRwxAllMode));
    CF_EXPECT(EnsureDirectoryExists(target.directories.chrome_os, kRwxAllMode));
  }
  return {};
}

Result<std::optional<Build>> GetBuildHelper(
    BuildApi<BuildString, Build>& build_api,
    const std::optional<BuildString>& build_source,
    const std::string& fallback_target) {
  if (!build_source) {
    return std::nullopt;
  }
  BuildString source = WithFallbackTarget(*build_source, fallback_target);
  return CF_EXPECT(build_api.GetBuild(source),
                   "Unable to create build from (" << source << ")");
}

Result<Builds> GetBuilds(BuildApi<BuildString, Build>& build_api,
                         const BuildStrings& build_sources) {
  CF_TRACE("GetBuilds");
  return Builds{
      .default_build = CF_EXPECT(GetBuildHelper(
          build_api, build_sources.default_build, kDefaultBuildTarget)),
      .system = CF_EXPECT(GetBuildHelper(build_api, build_sources.system_build,
                                         kDefaultBuildTarget)),
      .kernel = CF_EXPECT(
          GetBuildHelper(build_api, build_sources.kernel_build, "kernel")),
      .boot = CF_EXPECT(GetBuildHelper(build_api, build_sources.boot_build,
                                       "gki_x86_64-user")),
      .vendor_boot_image = CF_EXPECT(
          GetBuildHelper(build_api, build_sources.vendor_boot_image_build,
                         kDefaultBuildTarget)),
      .dice_handover = CF_EXPECT(GetBuildHelper(
          build_api, build_sources.dice_handover_build, kDefaultBuildTarget)),
      .bootloader = CF_EXPECT(GetBuildHelper(
          build_api, build_sources.bootloader_build, "u-boot_crosvm_x86_64")),
      .android_efi_loader = CF_EXPECT(
          GetBuildHelper(build_api, build_sources.android_efi_loader_build,
                         "gbl_efi_dist_and_test")),
      .otatools = CF_EXPECT(GetBuildHelper(
          build_api, build_sources.otatools_build, kDefaultBuildTarget)),
      .test_suites = CF_EXPECT(GetBuildHelper(
          build_api, build_sources.test_suites_build, kDefaultBuildTarget)),
      .chrome_os = build_sources.chrome_os_build,
  };
}

Result<void> UpdateTargetsWithBuilds(BuildApi<BuildString, Build>& build_api,
                                     std::vector<Target>& targets) {
  for (auto& target : targets) {
    target.builds = CF_EXPECT(GetBuilds(build_api, target.build_strings));
  }
  return {};
}

bool HostMatchesDefaultBuildString(
    const HostToolsTarget& host_target,
    const std::optional<BuildString>& fallback_host_build_string) {
  return host_target.build_string.has_value() &&
         fallback_host_build_string.has_value() &&
         WithFallbackTarget(*host_target.build_string, kDefaultBuildTarget) ==
             WithFallbackTarget(*fallback_host_build_string,
                                kDefaultBuildTarget);
}

Result<Build> GetHostBuild(
    BuildApi<BuildString, Build>& build_api, const HostToolsTarget& host_target,
    const std::optional<BuildString>& fallback_host_build_string,
    const std::optional<Build>& fallback_host_build) {
  if (host_target.build_string.has_value()) {
    if (fallback_host_build.has_value() &&
        HostMatchesDefaultBuildString(host_target,
                                      fallback_host_build_string)) {
      return *fallback_host_build;
    }
    const std::optional<Build> host_package_build = CF_EXPECT(GetBuildHelper(
        build_api, host_target.build_string, kDefaultBuildTarget));
    if (host_package_build.has_value()) {
      return *host_package_build;
    }
  } else if (fallback_host_build.has_value()) {
    return *fallback_host_build;
  }
  return CF_ERR(
      "Either `--host_package_build` or `--default_build` needs to be "
      "specified. Try `--default_build=aosp-android-latest-release/"
      "aosp_cf_x86_64_only_phone-userdebug");
}

template <typename UrlBuild>
Result<void> CheckObjectIsNamed(const UrlBuild& build,
                                const std::string& name) {
  CF_EXPECTF(name == *build.object ||
                 IsArchiveMember(build.object, build.filepath, name),
             "The build '{}' holds only '{}', so it has no '{}'.", build.id,
             *build.object, name);
  return {};
}

// The host package is fetched asynchronously, so without this check a build
// that has none only says so after every target has been fetched.
Result<void> CheckHostPackagePresent(const Build& build) {
  const std::string name = HostPackageName(build);
  if (const GcsBuild* gcs = std::get_if<GcsBuild>(&build)) {
    if (gcs->object.has_value()) {
      CF_EXPECT(CheckObjectIsNamed(*gcs, name),
                "Name a build that has a host package with "
                "`--host_package_build`.");
    } else {
      CF_EXPECTF(BuildHasArtifact(build, name),
                 "The build '{}' has no host package '{}'.  It holds [{}].  "
                 "Name a build that has one with `--host_package_build`.",
                 gcs->id, name, absl::StrJoin(GcsArtifactNames(*gcs), ", "));
    }
  } else if (const HttpBuild* http = std::get_if<HttpBuild>(&build)) {
    // A plain HTTPS directory has no listing, so its host package is only
    // known to be absent when the download answers 404.
    if (http->object.has_value()) {
      CF_EXPECT(CheckObjectIsNamed(*http, name),
                "Name a build that has a host package with "
                "`--host_package_build`.");
    }
  }
  return {};
}

Result<std::string> SaveConfig(FetcherConfig& config,
                               const std::string& target_directory) {
  // Due to constraints of the build system, artifacts intentionally cannot
  // determine their own build id. So it's unclear which build number fetch_cvd
  // itself was built at.
  // https://android.googlesource.com/platform/build/+/979c9f3/Changes.md#build_number
  const std::string fetcher_path = target_directory + "/fetcher_config.json";

  CvdFile config_member = CF_EXPECT(BuildFetcherConfigMember(
      FileSource::GENERATED, "", "", fetcher_path, target_directory));
  CF_EXPECT(config.add_cvd_file(std::move(config_member)));

  config.SaveToFile(fetcher_path);

  for (const auto& file : config.get_cvd_files()) {
    VLOG(1) << target_directory << "/" << file.second.file_path << "\n";
  }
  return fetcher_path;
}

Result<void> FetchDefaultTarget(FetchBuildContext& context,
                                bool keep_downloaded_archives,
                                const DownloadFlags& flags,
                                bool has_system_build) {
  CF_TRACE("FetchDefaultTarget");

  constexpr char kSignedPrefix[] = "signed/signed-";
  // Some older builds might not have misc_info.txt, so permit errors on
  // fetching misc_info.txt
  if (!context.Artifact("misc_info.txt").Download().has_value()) {
    VLOG(0) << "Failed to download misc_info.txt, continuing";
  }
  const bool download_target_files =
      has_system_build || flags.download_target_files_zip;
  const bool use_target_files =
      download_target_files || flags.dynamic_super_image;
  if (flags.download_img_zip) {
    LOG(INFO) << "Downloading image zip for " << context;
    const std::string img_zip_name =
        CF_EXPECT(context.GetBuildZipName(BuildZipKind::kImages));
    std::string img_zip_artifact_name = img_zip_name;
    if (IsSignedBuild(context.Build())) {
      if (!use_target_files) {
        img_zip_artifact_name = kSignedPrefix + img_zip_artifact_name;
        LOG(INFO) << "Attempting to fetch SIGNED default image zip: "
                  << img_zip_artifact_name;
      } else {
        LOG(INFO) << "Signed build is available, but using the unsigned "
                     "build because other unsigned builds will be used "
                     "to mix a new super image.";
      }
    }
    FetchArtifact img_zip = context.Artifact(img_zip_artifact_name);
    CF_EXPECT(img_zip.Download());
    CF_EXPECT(img_zip.ExtractAll());
    if (!keep_downloaded_archives) {
      CF_EXPECT(img_zip.DeleteLocalFile());
    }
  }
  if (use_target_files) {
    const std::string target_files_name =
        CF_EXPECT(context.GetBuildZipName(BuildZipKind::kTargetFiles));
    FetchArtifact target_files = context.Artifact(target_files_name);
    if (download_target_files) {
      LOG(INFO) << "Downloading target files zip for " << context;
      const std::string download_location =
          fmt::format("default/{}", target_files_name);
      CF_EXPECT(target_files.DownloadTo(download_location));
    }
    if (flags.dynamic_super_image) {
      ReadableZip* target_files_zip = CF_EXPECT(target_files.AsZip());
      std::unique_ptr<ReaderSeeker> ab_partitions_source =
          CF_EXPECT(target_files_zip->OpenReadOnly("META/ab_partitions.txt"));
      CF_EXPECT(ab_partitions_source.get());
      const std::string ab_partitions_contents =
          CF_EXPECT(ReadToString(*ab_partitions_source));

      CF_EXPECT(target_files.ExtractOneTo("META/ab_partitions.txt",
                                          "default/ab_partitions.txt"));

      std::vector<absl::string_view> ab_files =
          absl::StrSplit(ab_partitions_contents, '\n');
      ab_files.emplace_back("super_empty");
      for (absl::string_view ab_file : ab_files) {
        if (ab_file.empty()) {
          continue;
        }
        const std::string member = fmt::format("IMAGES/{}.img", ab_file);
        const std::string output = fmt::format("default/{}.img", ab_file);
        CF_EXPECT(target_files.ExtractOneTo(member, output));
      }
    }
  }
  return {};
}

Result<void> FetchSystemTarget(FetchBuildContext& context,
                               bool download_img_zip,
                               const bool keep_downloaded_archives) {
  CF_TRACE("FetchSystemTarget");

  const std::string target_files_name =
      CF_EXPECT(context.GetBuildZipName(BuildZipKind::kTargetFiles));
  FetchArtifact target_files = context.Artifact(target_files_name);

  CF_EXPECT(
      target_files.DownloadTo(fmt::format("system/{}", target_files_name)));

  if (download_img_zip) {
    LOG(INFO) << "Downloading system image zip for " << context;
    if (!target_files.ExtractOneTo("IMAGES/system.img", "system.img")
             .has_value()) {
      LOG(INFO) << "Unable to retrieve system.img from target files, falling "
                   "back to system *-img-*.zip for system image";
      const std::string system_img_zip_name =
          CF_EXPECT(context.GetBuildZipName(BuildZipKind::kImages));
      FetchArtifact system_files = context.Artifact(system_img_zip_name);

      CF_EXPECT(system_files.Download());
      CF_EXPECT(system_files.ExtractOne("system.img"));
      CF_EXPECT(system_files.ExtractOne("product.img"));

      if (!keep_downloaded_archives) {
        CF_EXPECT(system_files.DeleteLocalFile());
      }
    }

    static constexpr absl::string_view kSystemImageFiles[] = {
        "init_boot", "product", "pvmfw", "system_ext", "vbmeta_system",
    };
    for (absl::string_view system_image : kSystemImageFiles) {
      std::string member = fmt::format("IMAGES/{}.img", system_image);
      std::string rename_to = fmt::format("{}.img", system_image);
      if (!target_files.ExtractOneTo(member, rename_to).has_value()) {
        VLOG(0) << "Failed to extract " << member;
      }
    }
  }
  return {};
}

Result<void> FetchKernelTarget(FetchBuildContext context) {
  CF_TRACE("FetchKernelTarget");

  if (std::optional<std::string> filepath = context.GetFilepath()) {
    CF_EXPECT(context.Artifact(*filepath).DownloadTo("kernel"));
  } else if (!context.Artifact("bzImage").DownloadTo("kernel").has_value()) {
    // If the kernel is from an arm/aarch64 build, the artifact will be called
    // Image.
    CF_EXPECT(context.Artifact("Image").DownloadTo("kernel"));
  }

  // Certain kernel builds do not have corresponding ramdisks.
  if (!context.Artifact("initramfs.img").Download().has_value()) {
    VLOG(0) << "No initramfs.img for kernel build, ignoring";
  }
  return {};
}

Result<void> FetchBootTarget(FetchBuildContext& context,
                             bool keep_downloaded_archives) {
  CF_TRACE("FetchBootTarget");

  const std::optional<std::string> filepath = context.GetFilepath();
  const std::string to_download =
      filepath.has_value()
          ? *filepath
          : CF_EXPECT(context.GetBuildZipName(BuildZipKind::kImages));
  FetchArtifact artifact = context.Artifact(to_download);
  CF_EXPECT(artifact.Download());

  if (!filepath.has_value()) {
    CF_EXPECT(artifact.ExtractOne("boot.img"));
    CF_EXPECT(artifact.ExtractOne("vendor_boot.img"));
    if (!keep_downloaded_archives) {
      CF_EXPECT(artifact.DeleteLocalFile());
    }
  }

  return {};
}

Result<void> FetchVendorBootImageTarget(FetchBuildContext& context,
                                        const bool keep_downloaded_archives) {
  if (const std::optional<std::string> filepath = context.GetFilepath();
      filepath.has_value()) {
    LOG(INFO) << "Downloading " << *filepath << " to vendor_boot.img for "
              << context;
    CF_EXPECT(context.Artifact(*filepath).DownloadTo("vendor_boot.img"));
  } else {
    LOG(INFO) << "Extracting vendor_boot.img from image zip for " << context;
    FetchArtifact img_zip = context.Artifact(
        CF_EXPECT(context.GetBuildZipName(BuildZipKind::kImages)));
    CF_EXPECT(img_zip.Download());
    CF_EXPECT(img_zip.ExtractOne("vendor_boot.img"));
    if (!keep_downloaded_archives) {
      CF_EXPECT(img_zip.DeleteLocalFile());
    }
  }
  return {};
}

Result<void> FetchDiceHandoverTarget(FetchBuildContext& context) {
  std::string filepath = context.GetFilepath().value_or("dice_handover");
  LOG(INFO) << "Downloading " << filepath << " to dice_handover for "
            << context;
  CF_EXPECT(context.Artifact(filepath).DownloadTo("dice_handover"));
  return {};
}

Result<void> FetchBootloaderTarget(FetchBuildContext& context) {
  CF_TRACE("FetchBootloaderTarget");

  if (std::optional<std::string> filepath = context.GetFilepath()) {
    CF_EXPECT(context.Artifact(*filepath).DownloadTo("bootloader"));
  } else if (!context.Artifact("u-boot.rom")
                  .DownloadTo("bootloader")
                  .has_value()) {
    // If the bootloader is from an arm/aarch64 build, the artifact will be of
    // filetype bin.
    CF_EXPECT(context.Artifact("u-boot.bin").DownloadTo("bootloader"));
  }
  return {};
}

Result<void> FetchAndroidEfiLoaderTarget(FetchBuildContext& context) {
  CF_TRACE("FetchAndroidEfiLoaderTarget");

  std::string filename = context.GetFilepath().value_or("gbl_x86_64.efi");
  CF_EXPECT(context.Artifact(filename).DownloadTo("android_efi_loader.efi"));
  return {};
}

Result<void> FetchOtaToolsTarget(FetchBuildContext& context,
                                 bool keep_downloaded_archives) {
  CF_TRACE("FetchOtaToolsTarget");

  FetchArtifact otatools = context.Artifact("otatools.zip");
  CF_EXPECT(otatools.Download());
  CF_EXPECT(otatools.ExtractAll());
  if (!keep_downloaded_archives) {
    CF_EXPECT(otatools.DeleteLocalFile());
  }
  return {};
}

Result<void> FetchTestSuitesTarget(FetchBuildContext& context,
                                   bool keep_downloaded_archives) {
  CF_TRACE("FetchTestSuitesTarget");

  FetchArtifact android_cts = context.Artifact("android-cts.zip");
  // TODO(b/468074996): determine what tradefed actually needs and potentially
  // expose a flag to allow downloading specific parts of the entire zip.
  CF_EXPECT(android_cts.Download());
  CF_EXPECT(android_cts.ExtractAll());
  if (!keep_downloaded_archives) {
    CF_EXPECT(android_cts.DeleteLocalFile());
  }
  return {};
}

Result<void> FetchChromeOsTarget(
    LuciBuildApi& luci_build_api,
    const ChromeOsBuildString& chrome_os_build_string,
    const TargetDirectories& target_directories,
    const bool keep_downloaded_archives, FetcherConfig& config,
    FetchTracer::Trace trace) {
  CF_TRACE("FetchChromeOsTarget");

  auto artifacts_opt =
      CF_EXPECT(luci_build_api.GetBuildArtifacts(chrome_os_build_string));
  auto artifacts = CF_EXPECT(std::move(artifacts_opt));
  trace.CompletePhase("Get build artifacts");
  std::string archive_name = "chromiumos_test_image.tar.xz";
  CF_EXPECT(Contains(artifacts.artifact_files, archive_name));
  auto archive_path = target_directories.root + "/" + archive_name;
  CF_EXPECT(luci_build_api.DownloadArtifact(artifacts.artifact_link,
                                            archive_name, archive_path));
  trace.CompletePhase("Download test image", FileSize(archive_path));
  std::vector<std::string> archive_files = CF_EXPECT(ExtractArchiveContents(
      archive_path, target_directories.chrome_os, keep_downloaded_archives));
  trace.CompletePhase("Extract");
  for (std::string& archive_file : archive_files) {
    CvdFile config_member = CF_EXPECT(BuildFetcherConfigMember(
        FileSource::CHROME_OS_BUILD, "", "", std::move(archive_file),
        target_directories.root));
    CF_EXPECT(config.add_cvd_file(std::move(config_member)));
  }
  return {};
}

Result<void> FetchRemainingTargetBuilds(FetchContext& fetch_context,
                                        const DownloadFlags& flags,
                                        const bool keep_downloaded_archives) {
  CF_TRACE("FetchRemainingTargetBuilds");

  if (std::optional<FetchBuildContext> context = fetch_context.SystemBuild()) {
    CF_EXPECT(FetchSystemTarget(*context, flags.download_img_zip,
                                keep_downloaded_archives));
  }

  if (std::optional<FetchBuildContext> context = fetch_context.KernelBuild()) {
    CF_EXPECT(FetchKernelTarget(*context));
  }

  if (std::optional<FetchBuildContext> context = fetch_context.BootBuild()) {
    CF_EXPECT(FetchBootTarget(*context, keep_downloaded_archives));
  }

  if (std::optional<FetchBuildContext> ctx = fetch_context.BootloaderBuild()) {
    CF_EXPECT(FetchBootloaderTarget(*ctx));
  }

  if (std::optional<FetchBuildContext> ctx =
          fetch_context.AndroidEfiLoaderBuild()) {
    CF_EXPECT(FetchAndroidEfiLoaderTarget(*ctx));
  }

  if (std::optional<FetchBuildContext> ctx = fetch_context.OtaToolsBuild()) {
    CF_EXPECT(FetchOtaToolsTarget(*ctx, keep_downloaded_archives));
  }

  if (std::optional<FetchBuildContext> ctx = fetch_context.TestSuitesBuild()) {
    CF_EXPECT(FetchTestSuitesTarget(*ctx, keep_downloaded_archives));
  }

  if (std::optional<FetchBuildContext> context =
          fetch_context.VendorBootImageBuild()) {
    CF_EXPECT(FetchVendorBootImageTarget(*context, keep_downloaded_archives));
  }

  if (std::optional<FetchBuildContext> context =
          fetch_context.DiceHandoverBuild()) {
    CF_EXPECT(FetchDiceHandoverTarget(*context));
  }

  return {};
}

bool AllTargetsHaveDefaultImageZip(const std::vector<Target>& targets) {
  if (targets.empty()) {
    return false;
  }
  for (const Target& target : targets) {
    if (!target.builds.default_build.has_value() ||
        !target.download_flags.download_img_zip) {
      return false;
    }
  }
  return true;
}

bool IsTargetDefaultLauncherCompatible(const Target& target,
                                       const FetcherConfig& config) {
  constexpr char kGuestConfigFilename[] = "cuttlefish-guest-config.txtpb";
  const std::map<std::string, CvdFile> files = config.get_cvd_files();
  const std::map<std::string, CvdFile>::const_iterator it =
      files.find(kGuestConfigFilename);
  if (it == files.end() || it->second.source != FileSource::DEFAULT_BUILD) {
    return false;
  }
  const std::string path =
      fmt::format("{}/{}", target.directories.root, kGuestConfigFilename);
  const Result<std::string> contents = ReadFileContents(path);
  if (!contents.has_value()) {
    LOG(WARNING) << "Failed to check default_launcher_compatible for '"
                 << target.directories.root
                 << "'; falling back to host package download: "
                 << contents.error();
    return false;
  }
  config::GuestConfigFile proto_config;
  google::protobuf::TextFormat::Parser parser;
  parser.AllowUnknownField(true);
  if (!parser.ParseFromString(*contents, &proto_config)) {
    LOG(WARNING) << "Failed to check default_launcher_compatible for '"
                 << target.directories.root << "'; failed to parse '" << path
                 << "'; falling back to host package download";
    return false;
  }
  return proto_config.default_launcher_compatible();
}

Result<FetchResult> Fetch(const FetchFlags& flags,
                          const std::string& cache_base_path,
                          const HostToolsTarget& host_target,
                          std::vector<Target>& targets) {
  CF_TRACE("Fetch");

#ifdef __BIONIC__
  // TODO(schuffelen): Find a better way to deal with tzdata
  setenv("ANDROID_TZDATA_ROOT", "/", /* overwrite */ 0);
  setenv("ANDROID_ROOT", "/", /* overwrite */ 0);
#endif

  Downloaders downloaders = CF_EXPECT(Downloaders::Create(
      flags.build_api_flags, flags.target_directory, cache_base_path));

  FetchTracer tracer;
  FetchTracer::Trace prefetch_trace = tracer.NewTrace("PreFetch actions");
  CF_EXPECT(UpdateTargetsWithBuilds(downloaders.Builds(), targets));
  std::optional<BuildString> fallback_host_build_string = std::nullopt;
  std::optional<Build> fallback_host_build = std::nullopt;
  if (!targets.empty()) {
    fallback_host_build_string = targets[0].build_strings.default_build;
    fallback_host_build = targets[0].builds.default_build;
  }
  const Build host_target_build =
      CF_EXPECT(GetHostBuild(downloaders.Builds(), host_target,
                             fallback_host_build_string, fallback_host_build));
  prefetch_trace.CompletePhase("GetBuilds");

  const bool force_symlink_only =
      flags.host_substitutions == std::vector<std::string>{"only"};
  const bool can_symlink = CanSymlinkHostPackage();
  const bool has_substitution_override =
      !flags.host_substitutions.empty() ||
      StringFromEnv("LOCAL_DEBIAN_SUBSTITUTION_MARKER_FILE").has_value();
  const bool has_explicit_host_package_override =
      host_target.build_string.has_value() &&
      !HostMatchesDefaultBuildString(host_target, fallback_host_build_string);
  const bool fetch_host_eagerly =
      !force_symlink_only &&
      (flags.keep_downloaded_archives || has_substitution_override ||
       !can_symlink || !AllTargetsHaveDefaultImageZip(targets) ||
       has_explicit_host_package_override);

  std::future<Result<void>> host_package_future;
  const auto start_host_package_fetch = [&]() -> Result<void> {
    CF_EXPECT(CheckHostPackagePresent(host_target_build));
    host_package_future = std::async(
        std::launch::async, FetchHostPackage, std::ref(downloaders.Builds()),
        std::cref(host_target_build),
        std::cref(host_target.host_tools_directory),
        std::cref(flags.keep_downloaded_archives),
        std::cref(flags.host_substitutions), tracer.NewTrace("Host Package"));
    return {};
  };
  if (force_symlink_only) {
    host_package_future =
        std::async(std::launch::async, SymlinkHostPackage,
                   std::cref(host_target.host_tools_directory));
  } else if (fetch_host_eagerly) {
    CF_EXPECT(start_host_package_fetch());
  }

  bool all_targets_compatible = !targets.empty();
  size_t count = 1;
  FetchResult fetch_result;
  for (const Target& target : targets) {
    FetcherConfig config;
    FetchContext fetch_context(downloaders.Builds(), target.directories,
                               target.builds, config, tracer);
    LOG(INFO) << "Starting fetch to \"" << target.directories.root << "\"";
    if (std::optional<FetchBuildContext> context =
            fetch_context.DefaultBuild()) {
      const bool has_system_build = fetch_context.SystemBuild().has_value();
      CF_EXPECT(FetchDefaultTarget(*context, flags.keep_downloaded_archives,
                                   target.download_flags, has_system_build));
    }
    if (!host_package_future.valid() &&
        !IsTargetDefaultLauncherCompatible(target, config)) {
      all_targets_compatible = false;
      CF_EXPECT(start_host_package_fetch());
    }
    CF_EXPECT(FetchRemainingTargetBuilds(fetch_context, target.download_flags,
                                         flags.keep_downloaded_archives));

    if (target.builds.chrome_os) {
      CF_EXPECT(FetchChromeOsTarget(
          downloaders.Luci(), *target.builds.chrome_os, target.directories,
          flags.keep_downloaded_archives, config, tracer.NewTrace("ChromeOS")));
    }

    const std::string config_path =
        CF_EXPECT(SaveConfig(config, target.directories.root));
    fetch_result.fetch_artifacts.emplace_back(FetchArtifacts{
        .fetcher_config_path = config_path,
        .builds = target.builds,
    });
    LOG(INFO) << "Completed target fetch to '" << target.directories.root
              << "' (" << count << " out of " << targets.size() << ")";
    count++;
  }
  if (host_package_future.valid()) {
    VLOG(0) << "Waiting for host package fetch";
    CF_EXPECT(host_package_future.get());
  } else if (can_symlink && all_targets_compatible) {
    LOG(INFO) << "All targets declare default_launcher_compatible; symlinking "
                 "installed cuttlefish-common host package";
    CF_EXPECT(SymlinkHostPackage(host_target.host_tools_directory));
  } else {
    CF_EXPECT(start_host_package_fetch());
    CF_EXPECT(host_package_future.get());
  }
  VLOG(0) << "Performance stats:\n" << tracer.ToStyledString();
  fetch_result.fetch_size_bytes = tracer.TotalSizeBytes();

  LOG(INFO) << "Completed all fetches";
  return fetch_result;
}

}  // namespace

std::string GetFetchLogsFileName(const std::string& target_directory) {
  return target_directory + "/" + kLogNameFetch;
}

Result<FetchResult> FetchCvdMain(const FetchFlags& flags) {
  const bool append_subdirectory = ShouldAppendSubdirectory(flags);
  std::vector<Target> targets = GetFetchTargets(flags, append_subdirectory);
  HostToolsTarget host_target =
      HostToolsTarget::Create(flags, append_subdirectory);
  const std::string cache_base_path = PerUserCacheDir();
  CF_EXPECT(EnsureDirectoriesExist(host_target.host_tools_directory,
                                   cache_base_path, targets));
  return CF_EXPECT(Fetch(flags, cache_base_path, host_target, targets));
}

}  // namespace cuttlefish
