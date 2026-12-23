/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/graphics_flags.h"

#include <stddef.h>

#include <functional>
#include <ostream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "android-base/file.h"
#include "fmt/base.h"
#include "fmt/ostream.h"
#include "google/protobuf/io/tokenizer.h"
#include "google/protobuf/text_format.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/semver.h"
#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/graphics_detector/graphics_detector.pb.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/guest_hwui_renderer.h"
#include "cuttlefish/host/libs/config/guest_renderengine_backend.h"
#include "cuttlefish/host/libs/config/guest_renderer_preload.h"
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

#ifndef __APPLE__

struct AggregatingErrorCollector : public google::protobuf::io::ErrorCollector {
  void RecordError(int /* line */, int /* column */,
                   const absl::string_view message) override {
    if (!error_message.empty()) {
      absl::StrAppend(&error_message, "; ");
    }
    absl::StrAppend(&error_message, message);
  }

  void RecordWarning(int /* line */, int /* column */,
                     const absl::string_view /* message */) override {
    // Ignore warnings
  }

  std::string error_message;
};

struct CommonState {
  const VmmMode vmm_mode;
  const GuestConfig& guest_config;
  const HostInfo host_info;
  const gfxstream::proto::GraphicsAvailability& graphics_availability;
};

bool IsLikelySoftwareRenderer(const std::string& renderer) {
  const std::string lower_renderer = absl::AsciiStrToLower(renderer);
  return lower_renderer.find("llvmpipe") != std::string::npos;
}

bool IsAmdGpu(const gfxstream::proto::GraphicsAvailability& availability) {
  return (availability.has_egl() &&
          ((availability.egl().has_gles2_availability() &&
            availability.egl().gles2_availability().has_vendor() &&
            availability.egl().gles2_availability().vendor().find("AMD") !=
                std::string::npos) ||
           (availability.egl().has_gles3_availability() &&
            availability.egl().gles3_availability().has_vendor() &&
            availability.egl().gles3_availability().vendor().find("AMD") !=
                std::string::npos))) ||
         (availability.has_vulkan() &&
          !availability.vulkan().physical_devices().empty() &&
          availability.vulkan().physical_devices(0).has_name() &&
          availability.vulkan().physical_devices(0).name().find("AMD") !=
              std::string::npos);
}

using MeetsRequirementFunc = std::function<bool(const CommonState& common)>;

struct RequirementWithReason {
  MeetsRequirementFunc func;
  absl::string_view success_explanation;
  absl::string_view failure_explanation;
};

const std::unordered_map<GpuMode, std::vector<RequirementWithReason>>&
GetGpuModeRequirementsMap() {
  const RequirementWithReason kHostIsNonArm{
      .func =
          [](const CommonState& common) {
            return common.host_info.arch != Arch::Arm64;
          },
      .success_explanation = "The host is not ARM64.",
      .failure_explanation =
          "The host is ARM64. Not enabling accelerated modes on ARM64 until "
          "vhost-user-gpu has been more thoroughly tested. Please explicitly "
          "use --gpu_mode=gfxstream or --gpu_mode=gfxstream_guest_angle to "
          "enable for now.",
  };
  const RequirementWithReason kNotUsingHostQemu{
      .func =
          [](const CommonState& common) {
            return common.vmm_mode != VmmMode::kQemu || UseQemuPrebuilt();
          },
      .success_explanation = "The instance is not using the system QEMU.",
      .failure_explanation =
          "The instance is using the system QEMU which may not have Gfxstream "
          "support. Please explicitly use --gpu_mode=gfxstream or "
          "--gpu_mode=gfxstream_guest_angle to enable for now.",
  };
  const RequirementWithReason kGuestSupportsGfxstream{
      .func =
          [](const CommonState& common) {
            return common.guest_config.gfxstream_supported ||
                   common.guest_config.has_vulkan_gfxstream_apex;
          },
      .success_explanation = "The guest supports Gfxstream.",
      .failure_explanation =
          "The guest does not support Gfxstream. This is configured in the "
          "`android-info.txt` file associated with the guest target build.",
  };
  const RequirementWithReason kGuestSupportsVenus{
      .func =
          [](const CommonState& common) {
            return common.guest_config.venus_supported ||
                   common.guest_config.has_vulkan_venus_apex;
          },
      .success_explanation = "The guest supports Venus.",
      .failure_explanation =
          "The guest does not claim support for Venus. This is "
          "configured in the `android-info.txt` file associated with the guest "
          "target build.",
  };
  const RequirementWithReason kGuestSupportsLavapipe{
      .func =
          [](const CommonState& common) {
            return common.guest_config.guest_lavapipe_supported ||
                   common.guest_config.has_vulkan_lavapipe_apex;
          },
      .success_explanation = "The guest supports Lavapipe.",
      .failure_explanation =
          "The guest does not claim support for Lavapipe. This is "
          "configured in the `android-info.txt` file associated with the guest "
          "target build.",
  };
  const RequirementWithReason kHostGlesAvailable{
      .func =
          [](const CommonState& common) {
            const auto& availability = common.graphics_availability;
            const bool has_gles2 = availability.has_egl() &&
                                   availability.egl().has_gles2_availability();
            const bool has_gles3 = availability.has_egl() &&
                                   availability.egl().has_gles3_availability();
            return has_gles2 || has_gles3;
          },
      .success_explanation = "The host has GLES support.",
      .failure_explanation =
          "The host does not have GLES support. Please ensure the GLES "
          "userspace drivers are installed and available.",
  };
  const RequirementWithReason kHostGlesIsNonSoftwareRenderer{
      .func =
          [](const CommonState& common) {
            const auto& availability = common.graphics_availability;
            if (availability.has_egl()) {
              if (availability.egl().has_gles2_availability() &&
                  IsLikelySoftwareRenderer(
                      availability.egl().gles2_availability().renderer())) {
                return false;
              }
              if (availability.egl().has_gles3_availability() &&
                  IsLikelySoftwareRenderer(
                      availability.egl().gles3_availability().renderer())) {
                return false;
              }
            }
            return true;
          },
      .success_explanation =
          "The host GLES driver is not a software implementation.",
      .failure_explanation =
          "The host does not have a non-software implementation GLES driver. "
          "Consider enabling --gpu_mode=gfxstream_guest_angle_host_swiftshader "
          "for host software rendering which has a vetted software renderer.",
  };
  const RequirementWithReason kHostVulkanLoaderAvailable{
      .func =
          [](const CommonState& common) {
            const auto& availability = common.graphics_availability;
            return availability.vulkan_loader_available();
          },
      .success_explanation =
          "The host has the Vulkan loader installed and "
          "available.",
      .failure_explanation =
          "The host does not have the Vulkan loader installed. Please ensure "
          "the Vulkan loader is installed and available.",
  };
  const RequirementWithReason kHostVulkanDriverAvailable{
      .func =
          [](const CommonState& common) {
            const auto& availability = common.graphics_availability;
            return availability.has_vulkan();
          },
      .success_explanation = "The host has a Vulkan driver available.",
      .failure_explanation =
          "The host does not have a Vulkan driver available. Please ensure "
          "a Vulkan driver is installed.",
  };
  const RequirementWithReason kHostVulkanIsNonSoftwareRenderer{
      .func =
          [](const CommonState& common) {
            const auto& availability = common.graphics_availability;
            if (availability.has_vulkan() &&
                !availability.vulkan().physical_devices().empty()) {
              const auto type =
                  availability.vulkan().physical_devices(0).type();
              if (type != ::gfxstream::proto::VulkanPhysicalDevice::
                              TYPE_DISCRETE_GPU &&
                  type != ::gfxstream::proto::VulkanPhysicalDevice::
                              TYPE_INTEGRATED_GPU) {
                return false;
              }
            }
            return true;
          },
      .success_explanation =
          "The host Vulkan driver is not a software implementation.",
      .failure_explanation =
          "The host does not have a non-software implementation Vulkan driver. "
          "Consider enabling --gpu_mode=gfxstream_guest_angle_host_swiftshader "
          "for host software rendering which has a vetted software renderer.",
  };
  const RequirementWithReason kHostVulkanMemoryCanBeMappedIntoKvm{
      .func =
          [](const CommonState& common) {
            // Issue only reported on AMD so far.
            if (!IsAmdGpu(common.graphics_availability)) {
              return true;
            }

            auto semver_result = ParseSemVer(common.host_info.release);
            if (!semver_result.has_value()) {
              return false;
            }
            return semver_result->IsAtLeast(6, 13);
          },
      .success_explanation =
          "The host's KVM should be able to map GPU memory into the guest.",
      .failure_explanation =
          "The host's KVM is likely unable to map GPU memory into the guest's "
          "address space (see "
          "https://lore.kernel.org/all/"
          "20241010182427.1434605-1-seanjc@google.com/). "
          "Please ensure your host release is at least 6.13.",
  };
  static const auto* kGpuModeRequirements =
      new std::unordered_map<GpuMode, std::vector<RequirementWithReason>>{
          {
              GpuMode::Custom,
              /*no requirements*/ {},
          },
          {
              GpuMode::Gfxstream,
              {
                  kGuestSupportsGfxstream,
                  kHostGlesAvailable,
                  kHostGlesIsNonSoftwareRenderer,
                  kHostIsNonArm,
                  kHostVulkanLoaderAvailable,
                  kHostVulkanDriverAvailable,
                  kHostVulkanIsNonSoftwareRenderer,
              },
          },
          {
              GpuMode::GfxstreamGuestAngle,
              {
                  kGuestSupportsGfxstream,
                  kHostIsNonArm,
                  kHostVulkanLoaderAvailable,
                  kHostVulkanDriverAvailable,
                  kHostVulkanIsNonSoftwareRenderer,
                  kHostVulkanMemoryCanBeMappedIntoKvm,
                  kNotUsingHostQemu,
              },
          },
          {
              GpuMode::GfxstreamGuestAngleHostSwiftshader,
              {
                  kGuestSupportsGfxstream,
                  kHostIsNonArm,
                  kHostVulkanLoaderAvailable,
                  kNotUsingHostQemu,
              },
          },
          {
              GpuMode::GfxstreamGuestAngleHostLavapipe,
              {
                  kGuestSupportsGfxstream,
                  kHostIsNonArm,
                  kHostVulkanLoaderAvailable,
                  kNotUsingHostQemu,
              },
          },
          {
              GpuMode::Venus,
              {
                  kGuestSupportsVenus,
                  kHostVulkanLoaderAvailable,
                  kHostVulkanDriverAvailable,
                  kHostVulkanIsNonSoftwareRenderer,
                  kNotUsingHostQemu,
              },
          },
          {
              GpuMode::GuestLavapipe,
              {
                  kGuestSupportsLavapipe,
              },
          },
          {
              GpuMode::GuestSwiftshader,
              /*no requirements*/ {},
          },
          {
              GpuMode::None,
              /*no requirements*/ {},
          },
  };
  return *kGpuModeRequirements;
};

// TODO(b/503397840): remove after default updated.
bool EnableHostRenderingByDefault() { return false; }

std::vector<GpuMode> GetGpuModeCandidates(const GuestConfig& guest_config) {
  if (!guest_config.gpu_mode_candidates.empty()) {
    VLOG(0) << "GPU mode candidates provided by guest.";
    return guest_config.gpu_mode_candidates;
  }

  VLOG(0) << "GPU mode candidates not provided by guest config. "
             "Assuming the historically accepted modes.";

  std::vector<GpuMode> gpu_mode_candidates;
  if (EnableHostRenderingByDefault()) {
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngle);
    gpu_mode_candidates.push_back(GpuMode::Gfxstream);
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngleHostSwiftshader);
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngleHostLavapipe);
    gpu_mode_candidates.push_back(GpuMode::GuestSwiftshader);
    if (guest_config.venus_supported) {
      gpu_mode_candidates.push_back(GpuMode::Venus);
    }
    if (guest_config.guest_lavapipe_supported) {
      gpu_mode_candidates.push_back(GpuMode::GuestLavapipe);
    }
  } else {
    gpu_mode_candidates.push_back(GpuMode::Gfxstream);
    gpu_mode_candidates.push_back(GpuMode::GuestSwiftshader);
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngle);
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngleHostSwiftshader);
    gpu_mode_candidates.push_back(GpuMode::GfxstreamGuestAngleHostLavapipe);
    if (guest_config.venus_supported) {
      gpu_mode_candidates.push_back(GpuMode::Venus);
    }
    if (guest_config.guest_lavapipe_supported) {
      gpu_mode_candidates.push_back(GpuMode::GuestLavapipe);
    }
  }

  gpu_mode_candidates.push_back(GpuMode::None);

  return gpu_mode_candidates;
}

Result<bool> GpuModeRequirementsMet(const CommonState& common,
                                    const GpuMode gpu_mode) {
  const auto& requirements_map = GetGpuModeRequirementsMap();
  const auto requirements_it = requirements_map.find(gpu_mode);
  CF_EXPECTF(requirements_it != requirements_map.end(),
             "Failed to find requirements for mode {}", gpu_mode);
  const auto& requirements = requirements_it->second;

  VLOG(0) << "Checking requirements for --gpu_mode=" << GpuModeString(gpu_mode);
  bool all_requirements_met = true;
  for (size_t i = 0; i < requirements.size(); i++) {
    const RequirementWithReason& requirement = requirements[i];
    const bool meets_requirement = requirement.func(common);
    VLOG(0) << "  " << (i + 1) << ". "
            << (meets_requirement ? "PASSED: " : "FAILED: ")
            << (meets_requirement ? requirement.success_explanation
                                  : requirement.failure_explanation);
    all_requirements_met &= meets_requirement;
  }
  return all_requirements_met;
}

Result<std::vector<GpuMode>> GetSupportedGpuModeCandidates(
    const CommonState& common, const std::vector<GpuMode>& candidates) {
  std::vector<GpuMode> supported_candidates;
  supported_candidates.reserve(candidates.size());
  for (const GpuMode candidate : candidates) {
    if (CF_EXPECT(GpuModeRequirementsMet(common, candidate))) {
      VLOG(0) << "  All requirements met.";
      supported_candidates.push_back(candidate);
    } else {
      VLOG(0)
          << "  All requirements not met. Removing mode from candidate modes.";
    }
    VLOG(0) << "";
  }
  return supported_candidates;
}

const std::string kGfxstreamTransportAsg = "virtio-gpu-asg";
const std::string kGfxstreamTransportPipe = "virtio-gpu-pipe";

Result<std::unordered_map<std::string, bool>> ParseGfxstreamRendererFlag(
    const std::string& gpu_renderer_features_arg) {
  std::unordered_map<std::string, bool> features;

  for (const absl::string_view feature :
       absl::StrSplit(gpu_renderer_features_arg, ';')) {
    if (feature.empty()) {
      continue;
    }

    const std::vector<absl::string_view> feature_parts =
        absl::StrSplit(feature, ':');
    CF_EXPECTF(
        feature_parts.size() == 2,
        "Failed to parse renderer features from --gpu_renderer_features={}",
        gpu_renderer_features_arg);

    const absl::string_view feature_name = feature_parts[0];
    const absl::string_view feature_enabled = feature_parts[1];
    CF_EXPECTF(
        feature_enabled == "enabled" || feature_enabled == "disabled",
        "Failed to parse renderer features from --gpu_renderer_features={}",
        gpu_renderer_features_arg);

    features.emplace(feature_name, feature_enabled == "enabled");
  }

  return features;
}

std::string GetGfxstreamRendererFeaturesString(
    const std::unordered_map<std::string, bool>& features) {
  std::vector<std::string> parts;
  for (const auto& [feature_name, feature_enabled] : features) {
    parts.push_back(feature_name + ":" +
                    (feature_enabled ? "enabled" : "disabled"));
  }
  return absl::StrJoin(parts, ",");
}

bool HasMultipleGraphicsQueues(
    const gfxstream::proto::GraphicsAvailability& availability) {
  if (!availability.has_vulkan()) {
    return false;
  }
  const gfxstream::proto::VulkanAvailability& vulkan_availability =
      availability.vulkan();
  if (vulkan_availability.physical_devices().empty()) {
    return false;
  }
  const auto& physical_device = vulkan_availability.physical_devices(0);
  for (const auto& queue_family : physical_device.queue_families()) {
    if (!queue_family.has_supports_graphics()) continue;
    if (!queue_family.supports_graphics()) continue;

    // HWUI seems to only check the first queue family supporting graphics:
    return queue_family.has_queue_count() && queue_family.queue_count() >= 2;
  }
  return false;
}

bool NeedsMultiQueueEmulation(
    const GpuMode gpu_mode,
    const gfxstream::proto::GraphicsAvailability& availability) {
  if (gpu_mode == GpuMode::GfxstreamGuestAngleHostLavapipe) {
    // The Lavapipe driver packaged with the Cuttlefish host tools does not
    // appear in `availability`, and exposes multiple queues per family (since
    // Mesa 26.3, commit 261d29f247c0).
    return false;
  }
  if (gpu_mode == GpuMode::GfxstreamGuestAngleHostSwiftshader) {
    // The SwiftShader driver packaged with the Cuttlefish host tools does not
    // appear in `availability` and does not have multiple queues.
    return true;
  }
  return !HasMultipleGraphicsQueues(availability);
}

static std::unordered_set<std::string> kSupportedGpuContexts{
    "gfxstream-vulkan", "gfxstream-composer", "cross-domain", "magma"};

Result<bool> SelectGpuVhostUserMode(const GpuMode gpu_mode,
                                    const std::string& gpu_vhost_user_mode_arg,
                                    VmmMode vmm) {
  CF_EXPECT(gpu_vhost_user_mode_arg == kGpuVhostUserModeAuto ||
            gpu_vhost_user_mode_arg == kGpuVhostUserModeOn ||
            gpu_vhost_user_mode_arg == kGpuVhostUserModeOff);
  if (gpu_vhost_user_mode_arg == kGpuVhostUserModeAuto) {
    if (IsGuestRenderingMode(gpu_mode)) {
      VLOG(0) << "GPU vhost user auto mode: not needed for --gpu_mode="
              << GpuModeString(gpu_mode) << ". Not enabling vhost user gpu.";
      return false;
    }

    if (!VmManagerIsCrosvm(vmm)) {
      VLOG(0) << "GPU vhost user auto mode: not yet supported with " << vmm
              << ". Not enabling vhost user gpu.";
      return false;
    }

    // Android built ARM host tools seem to be incompatible with host GPU
    // libraries. Enable vhost user gpu which will run the virtio GPU device
    // in a separate process with a VMM prebuilt. See b/200592498.
    const auto host_arch = HostArch();
    if (host_arch == Arch::Arm64) {
      VLOG(0) << "GPU vhost user auto mode: detected arm64 host. Enabling "
                 "vhost user gpu.";
      return true;
    }

    VLOG(0) << "GPU vhost user auto mode: not needed. Not enabling vhost "
               "user gpu.";
    return false;
  }

  return gpu_vhost_user_mode_arg == kGpuVhostUserModeOn;
}

struct VhostUserGpuHostRendererFeatures {
  // If true, host Virtio GPU blob resources will be allocated with
  // external memory and exported file descriptors will be shared
  // with the VMM for mapping resources into the guest address space.
  bool external_blob = false;

  // If true, host Virtio GPU blob resources will be allocated with
  // shmem and exported file descriptors will be shared with the VMM
  // for mapping resources into the guest address space.
  //
  // This is an extension of the above external_blob that allows the
  // VMM to map resources without graphics API support but requires
  // additional features (VK_EXT_external_memory_host) from the GPU
  // driver and is potentially less performant.
  bool system_blob = false;
};

Result<VhostUserGpuHostRendererFeatures>
GetNeededVhostUserGpuHostRendererFeatures(
    GpuMode mode,
    const ::gfxstream::proto::GraphicsAvailability& availability) {
  VhostUserGpuHostRendererFeatures features = {};

  // No features needed for guest rendering.
  if (mode == GpuMode::GuestSwiftshader) {
    return features;
  }

  // For any passthrough graphics mode, external blob is needed for sharing
  // buffers between the vhost-user-gpu VMM process and the main VMM process.
  features.external_blob = true;

  // Prebuilt SwiftShader and Lavapipe include VK_EXT_external_memory_host.
  if (mode == GpuMode::GfxstreamGuestAngleHostSwiftshader ||
      mode == GpuMode::GfxstreamGuestAngleHostLavapipe) {
    features.system_blob = true;
  } else if (mode != GpuMode::Venus) {
    const bool has_external_memory_host =
        availability.has_vulkan() &&
        !availability.vulkan().physical_devices().empty() &&
        Contains(availability.vulkan().physical_devices(0).extensions(),
                 "VK_EXT_external_memory_host");

    CF_EXPECT(
        has_external_memory_host || mode != GpuMode::GfxstreamGuestAngle,
        "VK_EXT_external_memory_host is required for running with "
        "--gpu_mode=gfxstream_guest_angle and --enable_gpu_vhost_user=true");

    features.system_blob = has_external_memory_host;
  }

  return features;
}

struct AngleFeatureOverrides {
  std::string angle_feature_overrides_enabled;
  std::string angle_feature_overrides_disabled;
};

struct AngleFeatures {
  // Prefer linear filtering for YUV AHBs to pass
  // android.media.decoder.cts.DecodeAccuracyTest on older branches.
  // Generally not needed after b/315387961.
  bool prefer_linear_filtering_for_yuv = false;

  // Map unspecified color spaces to PASS_THROUGH to pass
  // android.media.codec.cts.DecodeEditEncodeTest and
  // android.media.codec.cts.EncodeDecodeTest.
  bool map_unspecified_color_space_to_pass_through = true;

  // b/264575911: Nvidia seems to have issues with YUV samplers with
  // 'lowp' and 'mediump' precision qualifiers.
  bool ignore_precision_qualifiers = false;

  // ANGLE has a feature to expose 3.2 early even if the device does
  // not fully support all of the 3.2 features. This should be
  // disabled for Cuttlefish as SwiftShader does not have geometry
  // shader nor tesselation shader support.
  bool disable_expose_opengles_3_2_for_testing = false;
};

std::ostream& operator<<(std::ostream& stream, const AngleFeatures& features) {
  fmt::print(stream, "ANGLE features: \n");
  fmt::print(stream, " - prefer_linear_filtering_for_yuv: {}\n",
             features.prefer_linear_filtering_for_yuv);
  fmt::print(stream, " - map_unspecified_color_space_to_pass_through: {}\n",
             features.map_unspecified_color_space_to_pass_through);
  fmt::print(stream, " - ignore_precision_qualifiers: {}\n",
             features.ignore_precision_qualifiers);
  return stream;
}

Result<AngleFeatures> GetNeededAngleFeaturesBasedOnQuirks(
    const GpuMode mode,
    const ::gfxstream::proto::GraphicsAvailability& availability) {
  AngleFeatures features = {};
  if (mode == GpuMode::GfxstreamGuestAngle) {
    if (availability.has_vulkan() &&
        !availability.vulkan().physical_devices().empty() &&
        availability.vulkan().physical_devices(0).has_quirks() &&
        availability.vulkan()
            .physical_devices(0)
            .quirks()
            .has_issue_with_precision_qualifiers_on_yuv_samplers()) {
      features.ignore_precision_qualifiers = true;
    }
  }

  if (mode == GpuMode::GuestSwiftshader ||
      mode == GpuMode::GfxstreamGuestAngleHostSwiftshader) {
    features.disable_expose_opengles_3_2_for_testing = true;
  }

  return features;
}

Result<AngleFeatureOverrides> GetNeededAngleFeatures(
    const GpuMode mode,
    const ::gfxstream::proto::GraphicsAvailability& availability) {
  const AngleFeatures features =
      CF_EXPECT(GetNeededAngleFeaturesBasedOnQuirks(mode, availability));
  VLOG(0) << features;

  std::vector<std::string> enable_feature_strings;
  std::vector<std::string> disable_feature_strings;
  if (features.prefer_linear_filtering_for_yuv) {
    enable_feature_strings.push_back("preferLinearFilterForYUV");
  }
  if (features.map_unspecified_color_space_to_pass_through) {
    enable_feature_strings.push_back("mapUnspecifiedColorSpaceToPassThrough");
  }
  if (features.ignore_precision_qualifiers) {
    disable_feature_strings.push_back("enablePrecisionQualifiers");
  }
  if (features.disable_expose_opengles_3_2_for_testing) {
    disable_feature_strings.push_back("exposeES32ForTesting");
  }

  return AngleFeatureOverrides{
      .angle_feature_overrides_enabled =
          absl::StrJoin(enable_feature_strings, ":"),
      .angle_feature_overrides_disabled =
          absl::StrJoin(disable_feature_strings, ":"),
  };
}

Result<GuestHwuiRenderer> SelectGuestHwuiRenderer(
    const GpuMode gpu_mode, const GuestConfig& guest_config,
    const std::string& guest_hwui_renderer_arg) {
  if (!guest_hwui_renderer_arg.empty()) {
    GuestHwuiRenderer hwui_renderer = CF_EXPECTF(
        ParseGuestHwuiRenderer(guest_hwui_renderer_arg),
        "Failed to parse HWUI renderer flag: {}", guest_hwui_renderer_arg);
    VLOG(0) << "Using explicitly provided HWUI renderer: "
            << ToString(hwui_renderer);
    return hwui_renderer;
  }

  // Only makes sense for Android guests:
  if (guest_config.android_version_number.empty()) {
    return GuestHwuiRenderer::kUnknown;
  }

  // TODO(b/533056543): after testing Gfxstream's virtual queue support.
  if (IsGfxstreamGuestAngleMode(gpu_mode) &&
      gpu_mode != GpuMode::GfxstreamGuestAngleHostSwiftshader) {
    VLOG(0) << "Selecting SkiaVk as the HWUI renderer for "
            << GpuModeString(gpu_mode)
            << " GPU mode which is GfxstreamGuestAngle* based.";
    return GuestHwuiRenderer::kSkiaVk;
  }

  if (gpu_mode == GpuMode::GuestLavapipe || gpu_mode == GpuMode::Venus) {
    VLOG(0) << "Selecting SkiaVk as the HWUI renderer for "
            << GpuModeString(gpu_mode) << " GPU mode.";
    return GuestHwuiRenderer::kSkiaVk;
  }

  return GuestHwuiRenderer::kUnknown;
}

Result<GuestRenderEngineBackend> SelectGuestRenderEngineBackend(
    const GpuMode gpu_mode, const GuestConfig& guest_config,
    const std::string& guest_renderengine_backend_arg) {
  if (!guest_renderengine_backend_arg.empty()) {
    const GuestRenderEngineBackend renderengine_backend = CF_EXPECTF(
        ParseGuestRenderEngineBackend(guest_renderengine_backend_arg),
        "Failed to parse RenderEngine backend flag: {}",
        guest_renderengine_backend_arg);
    VLOG(0) << "Using explicitly provided RenderEngine backend: "
            << ToString(renderengine_backend);
    return renderengine_backend;
  }

  // Only makes sense for Android guests:
  if (guest_config.android_version_number.empty()) {
    return GuestRenderEngineBackend::kUnknown;
  }

  // TODO(b/533056543): after testing Gfxstream's virtual queue support.
  if (IsGfxstreamGuestAngleMode(gpu_mode) &&
      gpu_mode != GpuMode::GfxstreamGuestAngleHostSwiftshader) {
    VLOG(0) << "Selecting SkiaVkThreaded as the RenderEngine backend for "
            << GpuModeString(gpu_mode)
            << " GPU mode which is GfxstreamGuestAngle* based.";
    return GuestRenderEngineBackend::kSkiaVkThreaded;
  }

  if (gpu_mode == GpuMode::GuestLavapipe || gpu_mode == GpuMode::Venus) {
    VLOG(0) << "Selecting SkiaVkThreaded as the RenderEngine backend for "
            << GpuModeString(gpu_mode) << " GPU mode.";
    return GuestRenderEngineBackend::kSkiaVkThreaded;
  }

  return GuestRenderEngineBackend::kUnknown;
}

Result<GuestRendererPreload> SelectGuestRendererPreload(
    const GpuMode gpu_mode, const GuestHwuiRenderer guest_hwui_renderer,
    const std::string& guest_renderer_preload_arg) {
  GuestRendererPreload guest_renderer_preload =
      GuestRendererPreload::kGuestDefault;

  if (!guest_renderer_preload_arg.empty()) {
    guest_renderer_preload =
        CF_EXPECT(ParseGuestRendererPreload(guest_renderer_preload_arg));
  }

  if (guest_renderer_preload == GuestRendererPreload::kAuto) {
    if (guest_hwui_renderer == GuestHwuiRenderer::kSkiaVk &&
        (gpu_mode == GpuMode::GfxstreamGuestAngle ||
         gpu_mode == GpuMode::GfxstreamGuestAngleHostSwiftshader)) {
      VLOG(0) << "Disabling guest renderer preload for Gfxstream based mode "
                 "when running with SkiaVk.";
      guest_renderer_preload = GuestRendererPreload::kDisabled;
    }
  }

  return guest_renderer_preload;
}

std::string SelectGfxstreamTransport(const GuestConfig& guest_config) {
  std::string gfxstream_transport = kGfxstreamTransportAsg;
  // Some older R branches are missing some Gfxstream backports
  // which introduced a backward incompatible change (b/267483000).
  if (guest_config.android_version_number == "11.0.0") {
    gfxstream_transport = kGfxstreamTransportPipe;
  }
  return gfxstream_transport;
}

Result<std::string> GetGfxstreamFeatures(
    const GpuMode gpu_mode, const GuestHwuiRenderer hwui_renderer,
    const GuestRenderEngineBackend renderengine_backend,
    const std::string& gpu_renderer_features_arg,
    const GuestConfig& guest_config,
    const gfxstream::proto::GraphicsAvailability& availability) {
  std::unordered_map<std::string, bool> features;

  // Apply features from host/mode requirements.
  if (gpu_mode == GpuMode::GfxstreamGuestAngleHostSwiftshader) {
    features["VulkanUseDedicatedAhbMemoryType"] = true;
  }

  // Apply features from guest/mode requirements.
  if (guest_config.gfxstream_gl_program_binary_link_status_supported) {
    features["GlProgramBinaryLinkStatus"] = true;
  }

  const bool uses_skiavk =
      hwui_renderer == GuestHwuiRenderer::kSkiaVk ||
      renderengine_backend == GuestRenderEngineBackend::kSkiaVkThreaded;
  if (uses_skiavk && NeedsMultiQueueEmulation(gpu_mode, availability)) {
    // SkiaVK requires a second graphics queue for AHB transfers.
    features["VulkanVirtualQueue"] = true;
  }

  // Apply feature overrides from --gpu_renderer_features.
  const auto feature_overrides =
      CF_EXPECT(ParseGfxstreamRendererFlag(gpu_renderer_features_arg));
  for (const auto& [feature_name, feature_enabled] : feature_overrides) {
    VLOG(0) << "GPU renderer feature " << feature_name << " overridden to "
            << (feature_enabled ? "enabled" : "disabled")
            << " via command line argument.";
    features[feature_name] = feature_enabled;
  }

  // Convert features back to a string for passing to the VMM.
  return GetGfxstreamRendererFeaturesString(features);
}

gfxstream::proto::GraphicsAvailability ProbeGraphicsAvailability() {
  TemporaryFile graphics_availability_file;

  Command graphics_detector_cmd(HostBinaryPath("graphics_detector"));
  graphics_detector_cmd.AddParameter(graphics_availability_file.path);

  Result<std::string> graphics_detector_stdout =
      RunAndCaptureStdout(std::move(graphics_detector_cmd));
  if (!graphics_detector_stdout.has_value()) {
    LOG(ERROR)
        << "Failed to run graphics detector, assuming no availability: \n"
        << graphics_detector_stdout.error();
    return {};
  }
  VLOG(0) << *graphics_detector_stdout;

  auto graphics_availability_content_result =
      ReadFileContents(graphics_availability_file.path);
  if (!graphics_availability_content_result.has_value()) {
    LOG(ERROR) << "Failed to read graphics availability from file "
               << graphics_availability_file.path << ":"
               << graphics_availability_content_result.error()
               << ". Assuming no availability.";
    return {};
  }
  const std::string& graphics_availability_content =
      graphics_availability_content_result.value();

  gfxstream::proto::GraphicsAvailability availability;

  google::protobuf::TextFormat::Parser parser;
  parser.AllowUnknownField(true);
  AggregatingErrorCollector error_collector;
  parser.RecordErrorsTo(&error_collector);
  if (!parser.ParseFromString(graphics_availability_content, &availability)) {
    LOG(ERROR) << "Failed to parse graphics detector output: "
               << graphics_availability_content
               << ". Error(s): " << error_collector.error_message
               << ". Assuming no availability.";
    return {};
  }

  VLOG(0) << "Host Graphics Availability:";
  for (absl::string_view line :
       absl::StrSplit(graphics_availability_content, '\n')) {
    VLOG(0) << line;
  }

  return availability;
}

#endif

}  // namespace

gfxstream::proto::GraphicsAvailability
GetGraphicsAvailabilityWithSubprocessCheck() {
  CF_TRACE("GetGraphicsAvailability");

#ifdef __APPLE__
  return {};
#else
  static const absl::NoDestructor<gfxstream::proto::GraphicsAvailability>
      kAvailability(ProbeGraphicsAvailability());
  return *kAvailability;
#endif
}

Result<GpuMode> SelectGpuMode(
    const GpuMode requested_gpu_mode, VmmMode vmm,
    const GuestConfig& guest_config, const std::string& gpu_context_types,
    const gfxstream::proto::GraphicsAvailability& graphics_availability) {
  CF_TRACE("SelectGpuMode");

#ifdef __APPLE__

  (void)vmm;
  (void)guest_config;
  (void)gpu_context_types;
  (void)graphics_availability;

  CF_EXPECT(requested_gpu_mode == GpuMode::Auto ||
            requested_gpu_mode == GpuMode::GuestSwiftshader ||
            requested_gpu_mode == GpuMode::None);
  if (requested_gpu_mode == GpuMode::Auto) {
    return GpuMode::GuestSwiftshader;
  }
  return requested_gpu_mode;

#else

  const CommonState common = {
      .vmm_mode = vmm,
      .guest_config = guest_config,
      .host_info = GetHostInfo(),
      .graphics_availability = graphics_availability,
  };
  if (requested_gpu_mode != GpuMode::Auto) {
    // User explicitly supplied a mode. Double check the requirements but only
    // log warnings and respect their choice:
    if (!CF_EXPECT(GpuModeRequirementsMet(common, requested_gpu_mode))) {
      LOG(ERROR)
          << "--gpu_mode=" << GpuModeString(requested_gpu_mode)
          << " was requested but the prerequisites were not detected "
             "so the device may not function correctly. Please consider "
             "switching to --gpu_mode=auto or --gpu_mode=guest_swiftshader.";
    }
    return requested_gpu_mode;
  }

  const std::vector<GpuMode> gpu_mode_candidates =
      GetGpuModeCandidates(guest_config);
  VLOG(0) << "Initial GPU mode candidates:";
  for (size_t i = 0; i < gpu_mode_candidates.size(); i++) {
    VLOG(0) << "  " << (i + 1) << ": " << GpuModeString(gpu_mode_candidates[i]);
  }
  VLOG(0) << "";

  const std::vector<GpuMode> supported_gpu_mode_candidates =
      CF_EXPECT(GetSupportedGpuModeCandidates(common, gpu_mode_candidates));

  if (supported_gpu_mode_candidates.empty()) {
    LOG(ERROR) << "Unexpected empty list of candidates...";
    return GpuMode::GuestSwiftshader;
  }

  VLOG(0) << "GPU mode candidates with satisfied requirements:";
  for (size_t i = 0; i < supported_gpu_mode_candidates.size(); i++) {
    VLOG(0) << "  " << (i + 1) << ": "
            << GpuModeString(supported_gpu_mode_candidates[i]);
  }
  VLOG(0) << "";

  const GpuMode selected_gpu_mode = supported_gpu_mode_candidates[0];
  VLOG(0) << "GPU auto mode: selecting --gpu_mode=" << selected_gpu_mode;

  if (selected_gpu_mode == GpuMode::Custom) {
    std::vector<std::string> requested_types =
        absl::StrSplit(gpu_context_types, ':');
    for (const std::string& requested : requested_types) {
      CF_EXPECT(kSupportedGpuContexts.count(requested) == 1,
                "unsupported context type: " + requested);
    }
  }

  return selected_gpu_mode;
#endif
}

#ifndef __APPLE__

Result<GraphicsSettings> GetGraphicsSettings(
    const GpuMode gpu_mode, const std::string& gpu_vhost_user_mode,
    const VmmMode vmm_mode,
    const ::gfxstream::proto::GraphicsAvailability& graphics_availability,
    const GuestConfig& guest_config, const std::string& guest_hwui_renderer,
    const std::string& guest_renderengine_backend,
    const std::string& guest_renderer_preload,
    const std::string& gpu_renderer_features) {
  CF_TRACE("GetGraphicsSettings");

  auto graphics_settings = GraphicsSettings{
      .enable_gpu_vhost_user = CF_EXPECT(
          SelectGpuVhostUserMode(gpu_mode, gpu_vhost_user_mode, vmm_mode)),
      .hwui_renderer = CF_EXPECT(
          SelectGuestHwuiRenderer(gpu_mode, guest_config, guest_hwui_renderer)),
      .renderengine_backend = CF_EXPECT(SelectGuestRenderEngineBackend(
          gpu_mode, guest_config, guest_renderengine_backend)),
  };
  const AngleFeatureOverrides angle_features =
      CF_EXPECT(GetNeededAngleFeatures(gpu_mode, graphics_availability));
  graphics_settings.angle_feature_overrides_enabled =
      angle_features.angle_feature_overrides_enabled;
  graphics_settings.angle_feature_overrides_disabled =
      angle_features.angle_feature_overrides_disabled;

  if (graphics_settings.enable_gpu_vhost_user) {
    const VhostUserGpuHostRendererFeatures gpu_vhost_user_features =
        CF_EXPECT(GetNeededVhostUserGpuHostRendererFeatures(
            gpu_mode, graphics_availability));
    graphics_settings.enable_gpu_external_blob =
        gpu_vhost_user_features.external_blob;
    graphics_settings.enable_gpu_system_blob =
        gpu_vhost_user_features.system_blob;
  }
  graphics_settings.guest_renderer_preload =
      CF_EXPECT(SelectGuestRendererPreload(
          gpu_mode, graphics_settings.hwui_renderer, guest_renderer_preload));
  if (IsGfxstreamMode(gpu_mode)) {
    graphics_settings.gfxstream_transport =
        SelectGfxstreamTransport(guest_config);
    graphics_settings.gfxstream_features_string =
        CF_EXPECT(GetGfxstreamFeatures(
            gpu_mode, graphics_settings.hwui_renderer,
            graphics_settings.renderengine_backend, gpu_renderer_features,
            guest_config, graphics_availability));
  }

  return graphics_settings;
}

#endif

}  // namespace cuttlefish
