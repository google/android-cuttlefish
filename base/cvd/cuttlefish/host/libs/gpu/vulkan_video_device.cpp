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

#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <ios>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/log/log.h"
#include "absl/log/vlog_is_on.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "vulkan/vk_platform.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"
#include "vulkan/vulkan_to_string.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

// Owns the dlopen handle. Never calls dlclose: the Vulkan loader and ICDs
// behind it keep global state that does not survive unloading.
struct VulkanLibrary {
  void* handle = nullptr;
  PFN_vkGetInstanceProcAddr vk_get_instance_proc_addr = nullptr;
};

Result<VulkanLibrary> LoadVulkan() {
  void* const handle = dlopen("libvulkan.so.1", RTLD_LAZY);
  CF_EXPECT_NE(handle, nullptr, "libvulkan.so.1 not available: " << dlerror());

  const PFN_vkGetInstanceProcAddr vk_get_instance_proc_addr =
      reinterpret_cast<PFN_vkGetInstanceProcAddr>(
          dlsym(handle, "vkGetInstanceProcAddr"));
  CF_EXPECT_NE(vk_get_instance_proc_addr, nullptr,
               "Cannot load vkGetInstanceProcAddr");
  return VulkanLibrary{
      .handle = handle,
      .vk_get_instance_proc_addr = vk_get_instance_proc_addr,
  };
}

Result<PFN_vkGetInstanceProcAddr> TryLoadVulkan() {
  static const Result<VulkanLibrary>* const cached =
      new Result<VulkanLibrary>(LoadVulkan());
  if (!cached->has_value()) {
    return CF_ERR(cached->error());
  }
  return cached->value().vk_get_instance_proc_addr;
}

constexpr const char* kRequiredDeviceExtensions[] = {
    VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,
    VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME,
    VK_KHR_VIDEO_ENCODE_AV1_EXTENSION_NAME,
};

constexpr const char* kValidationLayerName = "VK_LAYER_KHRONOS_validation";

// The encode path records vkCmdPipelineBarrier2 barriers and submits with
// vkQueueSubmit2, both core in Vulkan 1.3.
constexpr uint32_t kRequiredApiMajor = 1;
constexpr uint32_t kRequiredApiMinor = 3;
constexpr uint32_t kVulkanApiVersion =
    VK_MAKE_API_VERSION(0, kRequiredApiMajor, kRequiredApiMinor, 0);

constexpr float kQueuePriority = 1.0f;

struct SelectedDevice {
  vk::raii::PhysicalDevice physical_device{nullptr};
  std::string name;
  vk::PhysicalDeviceType device_type = vk::PhysicalDeviceType::eOther;
  uint32_t encode_queue_family = 0;
  uint32_t compute_queue_family = 0;
  bool sampler_ycbcr_conversion = false;
  VulkanAv1Capabilities av1_capabilities;
};

int DeviceTypeScore(vk::PhysicalDeviceType type) {
  switch (type) {
    case vk::PhysicalDeviceType::eDiscreteGpu:
      return 3;
    case vk::PhysicalDeviceType::eIntegratedGpu:
      return 2;
    case vk::PhysicalDeviceType::eVirtualGpu:
      return 1;
    default:
      return 0;
  }
}

bool ValidationRequested() {
  const char* const env = getenv("CUTTLEFISH_VULKAN_VALIDATION");
  return env != nullptr && strcmp(env, "1") == 0;
}

VKAPI_ATTR vk::Bool32 VKAPI_CALL VulkanDebugCallback(
    vk::DebugUtilsMessageSeverityFlagBitsEXT severity,
    vk::DebugUtilsMessageTypeFlagsEXT /*types*/,
    const vk::DebugUtilsMessengerCallbackDataEXT* data, void* /*user_data*/) {
  const char* const msg =
      (data != nullptr && data->pMessage != nullptr) ? data->pMessage : "";
  const char* const id_name =
      (data != nullptr && data->pMessageIdName != nullptr)
          ? data->pMessageIdName
          : "";

  std::string context;
  if (data != nullptr) {
    for (uint32_t i = 0; i < data->objectCount; i++) {
      const vk::DebugUtilsObjectNameInfoEXT& obj = data->pObjects[i];
      absl::StrAppendFormat(&context, " [%s 0x%x \"%s\"]",
                            vk::to_string(obj.objectType), obj.objectHandle,
                            obj.pObjectName != nullptr ? obj.pObjectName : "?");
    }
    for (uint32_t i = 0; i < data->cmdBufLabelCount; i++) {
      const char* const label = data->pCmdBufLabels[i].pLabelName != nullptr
                                    ? data->pCmdBufLabels[i].pLabelName
                                    : "?";
      absl::StrAppend(&context, " in<", label, ">");
    }
  }

  if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eError) {
    LOG(ERROR) << "Vulkan[" << id_name << "] " << msg << context;
  } else if (severity & vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning) {
    LOG(WARNING) << "Vulkan[" << id_name << "] " << msg << context;
  } else {
    VLOG(1) << "Vulkan[" << id_name << "] " << msg << context;
  }
  return vk::False;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::vector<VulkanVideoFormatSpec>>
QueryVideoFormats(const vk::raii::PhysicalDevice& physical_device,
                  const VkVideoProfileInfoKHR& profile,
                  VkImageUsageFlags usage) {
  const vk::VideoProfileInfoKHR cpp_profile = ToCppVideoProfile(profile);
  const vk::StructureChain<vk::PhysicalDeviceVideoFormatInfoKHR,
                           vk::VideoProfileListInfoKHR>
      format_info_chain{
          vk::PhysicalDeviceVideoFormatInfoKHR{
              .imageUsage = static_cast<vk::ImageUsageFlags>(usage),
          },
          vk::VideoProfileListInfoKHR{
              .profileCount = 1,
              .pProfiles = &cpp_profile,
          },
  };

  const std::vector<vk::VideoFormatPropertiesKHR> properties =
      CF_EXPECT(VkExpect(
          physical_device.getVideoFormatPropertiesKHR(format_info_chain.get()),
          "vkGetPhysicalDeviceVideoFormatPropertiesKHR"));
  CF_EXPECT_GT(properties.size(), 0u,
               "No video format for image usage 0x" << std::hex << usage);

  std::vector<VulkanVideoFormatSpec> specs;
  specs.reserve(properties.size());
  for (const vk::VideoFormatPropertiesKHR& prop : properties) {
    specs.push_back(VulkanVideoFormatSpec{
        .format = static_cast<VkFormat>(prop.format),
        .create_flags = static_cast<VkImageCreateFlags>(prop.imageCreateFlags),
        .image_type = static_cast<VkImageType>(prop.imageType),
        .tiling = static_cast<VkImageTiling>(prop.imageTiling),
        .usage_flags = static_cast<VkImageUsageFlags>(prop.imageUsageFlags),
    });
  }
  return specs;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI bool SupportsGpuImageConversion(
    const vk::raii::PhysicalDevice& physical_device,
    VkExtent2D max_coded_extent) {
  constexpr vk::ImageUsageFlags kPlaneUsage =
      vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc;
  constexpr vk::FormatFeatureFlags kRequiredFeatures =
      vk::FormatFeatureFlagBits::eStorageImage |
      vk::FormatFeatureFlagBits::eTransferSrc;
  constexpr std::array<vk::Format, 2> kPlaneFormats = {
      vk::Format::eR8Unorm,
      vk::Format::eR8G8Unorm,
  };
  for (const vk::Format format : kPlaneFormats) {
    const vk::FormatProperties format_props =
        physical_device.getFormatProperties(format);
    if ((format_props.optimalTilingFeatures & kRequiredFeatures) !=
        kRequiredFeatures) {
      VLOG(1) << "Vulkan NV12 compute shader unavailable: format "
              << vk::to_string(format)
              << " lacks optimal storage/transfer-src features";
      return false;
    }

    const vk::PhysicalDeviceImageFormatInfo2 format_info{
        .format = format,
        .type = vk::ImageType::e2D,
        .tiling = vk::ImageTiling::eOptimal,
        .usage = kPlaneUsage,
    };
    const vk::ResultValue<vk::ImageFormatProperties2> img_props =
        physical_device.getImageFormatProperties2(format_info);
    if (img_props.result != vk::Result::eSuccess) {
      VLOG(1) << "Vulkan NV12 compute shader unavailable: "
              << "vkGetPhysicalDeviceImageFormatProperties2 failed for "
              << vk::to_string(format) << ": "
              << vk::to_string(img_props.result);
      return false;
    }

    const vk::Extent3D& max_extent =
        img_props.value.imageFormatProperties.maxExtent;
    const uint32_t needed_width = format == vk::Format::eR8Unorm
                                      ? max_coded_extent.width
                                      : (max_coded_extent.width + 1) / 2;
    const uint32_t needed_height = format == vk::Format::eR8Unorm
                                       ? max_coded_extent.height
                                       : (max_coded_extent.height + 1) / 2;
    if (max_extent.width < needed_width || max_extent.height < needed_height) {
      VLOG(1) << "Vulkan NV12 compute shader unavailable: format "
              << vk::to_string(format) << " maxExtent " << max_extent.width
              << "x" << max_extent.height << " smaller than " << needed_width
              << "x" << needed_height;
      return false;
    }
  }
  return true;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<VulkanAv1Capabilities>
QueryVulkanAv1Capabilities(const vk::raii::PhysicalDevice& physical_device,
                           const vk::PhysicalDeviceProperties& properties,
                           bool supports_timeline_semaphore) {
  const Av1EncodeProfile profile;
  const vk::VideoProfileInfoKHR cpp_profile = ToCppVideoProfile(profile.info());
  const auto caps_chain = CF_EXPECT(
      VkExpect(physical_device.getVideoCapabilitiesKHR<
                   vk::VideoCapabilitiesKHR, vk::VideoEncodeCapabilitiesKHR,
                   vk::VideoEncodeAV1CapabilitiesKHR>(cpp_profile),
               "vkGetPhysicalDeviceVideoCapabilitiesKHR"));

  const vk::VideoCapabilitiesKHR& caps =
      caps_chain.get<vk::VideoCapabilitiesKHR>();
  const vk::VideoEncodeCapabilitiesKHR& encode_caps =
      caps_chain.get<vk::VideoEncodeCapabilitiesKHR>();
  const vk::VideoEncodeAV1CapabilitiesKHR& av1_caps =
      caps_chain.get<vk::VideoEncodeAV1CapabilitiesKHR>();

  VulkanAv1Capabilities result = {
      .vendor_id = properties.vendorID,
      .min_bitstream_buffer_offset_alignment =
          caps.minBitstreamBufferOffsetAlignment,
      .min_bitstream_buffer_size_alignment =
          caps.minBitstreamBufferSizeAlignment,
      .min_coded_extent = static_cast<VkExtent2D>(caps.minCodedExtent),
      .max_coded_extent = static_cast<VkExtent2D>(caps.maxCodedExtent),
      .max_dpb_slots = caps.maxDpbSlots,
      .max_active_reference_pictures = caps.maxActiveReferencePictures,
      .std_header_version =
          static_cast<VkExtensionProperties>(caps.stdHeaderVersion),
      .rate_control_modes = static_cast<VkVideoEncodeRateControlModeFlagsKHR>(
          encode_caps.rateControlModes),
      .max_rate_control_layers = encode_caps.maxRateControlLayers,
      .max_bitrate_bps = encode_caps.maxBitrate,
      .max_quality_levels = encode_caps.maxQualityLevels,
      .supported_encode_feedback_flags =
          static_cast<VkVideoEncodeFeedbackFlagsKHR>(
              encode_caps.supportedEncodeFeedbackFlags),
      .max_level = av1_caps.maxLevel,
      .coded_picture_alignment =
          static_cast<VkExtent2D>(av1_caps.codedPictureAlignment),
      .max_tiles = static_cast<VkExtent2D>(av1_caps.maxTiles),
      .superblock_sizes = static_cast<VkVideoEncodeAV1SuperblockSizeFlagsKHR>(
          av1_caps.superblockSizes),
      .max_single_reference_count = av1_caps.maxSingleReferenceCount,
      .single_reference_name_mask = av1_caps.singleReferenceNameMask,
      .min_q_index = av1_caps.minQIndex,
      .max_q_index = av1_caps.maxQIndex,
      .requires_gop_remaining_frames =
          av1_caps.requiresGopRemainingFrames == vk::True,
      .supports_timeline_semaphore = supports_timeline_semaphore,
      .supports_gpu_image_conversion = SupportsGpuImageConversion(
          physical_device, static_cast<VkExtent2D>(caps.maxCodedExtent)),
      .max_storage_buffer_range = properties.limits.maxStorageBufferRange,
      .input_formats = CF_EXPECT(QueryVideoFormats(
          physical_device, profile.info(), kVulkanAv1InputImageUsage)),
      .dpb_formats = CF_EXPECT(QueryVideoFormats(
          physical_device, profile.info(), kVulkanAv1DpbImageUsage)),
  };
  LogVulkanAv1Capabilities(result);
  return result;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<SelectedDevice> CheckPhysicalDevice(
    const vk::raii::PhysicalDevice& physical_device) {
  const vk::PhysicalDeviceProperties properties =
      physical_device.getProperties();
  CF_EXPECT_EQ(VK_API_VERSION_VARIANT(properties.apiVersion), 0u,
               "Unsupported Vulkan API variant");
  const uint32_t major = VK_API_VERSION_MAJOR(properties.apiVersion);
  const uint32_t minor = VK_API_VERSION_MINOR(properties.apiVersion);
  CF_EXPECT(major > kRequiredApiMajor ||
                (major == kRequiredApiMajor && minor >= kRequiredApiMinor),
            "Device does not support Vulkan 1.3");

  const std::vector<vk::ExtensionProperties> cpp_extensions =
      CF_EXPECT(VkExpect(physical_device.enumerateDeviceExtensionProperties(),
                         "vkEnumerateDeviceExtensionProperties"));
  std::vector<VkExtensionProperties> extensions;
  extensions.reserve(cpp_extensions.size());
  for (const vk::ExtensionProperties& ext : cpp_extensions) {
    extensions.push_back(static_cast<VkExtensionProperties>(ext));
  }
  CF_EXPECT(HasRequiredVideoEncodeExtensions(extensions),
            "Video encode extensions missing");

  // Query Vulkan 1.1+ queue family properties chained with
  // VkQueueFamilyVideoPropertiesKHR so we select an encode family that
  // actually supports AV1 (not merely H.264/H.265).
  const auto family_chains =
      physical_device.getQueueFamilyProperties2<vk::StructureChain<
          vk::QueueFamilyProperties2, vk::QueueFamilyVideoPropertiesKHR>>();
  std::vector<VulkanQueueFamilyInfo> families;
  families.reserve(family_chains.size());
  for (const auto& chain : family_chains) {
    families.push_back(VulkanQueueFamilyInfo{
        .properties = static_cast<VkQueueFamilyProperties>(
            chain.get<vk::QueueFamilyProperties2>().queueFamilyProperties),
        .video_codec_operations = static_cast<VkVideoCodecOperationFlagsKHR>(
            chain.get<vk::QueueFamilyVideoPropertiesKHR>()
                .videoCodecOperations),
    });
  }

  const uint32_t encode_family =
      CF_EXPECT(FindAv1VideoEncodeQueueFamily(families),
                "No video encode queue family supports AV1");
  const uint32_t compute_family =
      CF_EXPECT(FindComputeQueueFamily(families), "No compute queue family");

  const auto features =
      physical_device
          .getFeatures2<vk::PhysicalDeviceFeatures2,
                        vk::PhysicalDeviceSamplerYcbcrConversionFeatures,
                        vk::PhysicalDeviceSynchronization2Features,
                        vk::PhysicalDeviceTimelineSemaphoreFeatures,
                        vk::PhysicalDeviceVideoEncodeAV1FeaturesKHR>();

  CF_EXPECT(features.get<vk::PhysicalDeviceVideoEncodeAV1FeaturesKHR>()
                    .videoEncodeAV1 == vk::True,
            "Device does not offer the AV1 encode feature");
  CF_EXPECT(features.get<vk::PhysicalDeviceSynchronization2Features>()
                    .synchronization2 == vk::True,
            "Device does not offer synchronization2");

  const bool sampler_ycbcr_conversion =
      features.get<vk::PhysicalDeviceSamplerYcbcrConversionFeatures>()
          .samplerYcbcrConversion == vk::True;
  const bool timeline_semaphore =
      features.get<vk::PhysicalDeviceTimelineSemaphoreFeatures>()
          .timelineSemaphore == vk::True;

  VulkanAv1Capabilities av1_capabilities = CF_EXPECT(QueryVulkanAv1Capabilities(
      physical_device, properties, timeline_semaphore));
  CF_EXPECT(CheckVulkanAv1Capabilities(av1_capabilities));

  return SelectedDevice{
      .physical_device = physical_device,
      .name = std::string(properties.deviceName.data()),
      .device_type = properties.deviceType,
      .encode_queue_family = encode_family,
      .compute_queue_family = compute_family,
      .sampler_ycbcr_conversion = sampler_ycbcr_conversion,
      .av1_capabilities = std::move(av1_capabilities),
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<SelectedDevice> SelectPhysicalDevice(
    const vk::raii::Instance& instance) {
  const std::vector<vk::raii::PhysicalDevice> devices = CF_EXPECT(VkExpect(
      instance.enumeratePhysicalDevices(), "vkEnumeratePhysicalDevices"));
  CF_EXPECT_GT(devices.size(), 0u, "No Vulkan physical device");

  std::optional<SelectedDevice> best;
  for (const vk::raii::PhysicalDevice& device : devices) {
    Result<SelectedDevice> candidate = CheckPhysicalDevice(device);
    if (!candidate.has_value()) {
      VLOG(1) << "Vulkan video: skipping physical device: "
              << candidate.error();
      continue;
    }
    if (!best.has_value() || DeviceTypeScore(candidate->device_type) >
                                 DeviceTypeScore(best->device_type)) {
      best = std::move(*candidate);
    }
  }
  CF_EXPECT(best.has_value(), "No physical device supports AV1 video encode");
  return std::move(*best);
}

struct InstanceWithDebug {
  vk::raii::Instance instance{nullptr};
  std::optional<vk::raii::DebugUtilsMessengerEXT> debug_messenger;
  bool debug_utils_enabled = false;
};

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<InstanceWithDebug> CreateInstance(
    const vk::raii::Context& vk_ctx) {
  std::vector<const char*> layers;
  std::vector<const char*> extensions;
  bool enable_debug_messenger = false;

  // Enable VK_EXT_debug_utils whenever available so object names and command
  // buffer labels show up in RenderDoc, Aftermath, driver crash dumps, and
  // validation output even without validation layers active.
  const Result<std::vector<vk::ExtensionProperties>> avail_exts =
      VkExpect(vk_ctx.enumerateInstanceExtensionProperties(),
               "vkEnumerateInstanceExtensionProperties");
  const bool has_debug_ext =
      avail_exts.has_value() &&
      std::ranges::any_of(
          *avail_exts, [](const vk::ExtensionProperties& ext) -> bool {
            return strcmp(ext.extensionName.data(),
                          VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
          });
  if (has_debug_ext) {
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  }

  if (ValidationRequested()) {
    const Result<std::vector<vk::LayerProperties>> avail_layers =
        VkExpect(vk_ctx.enumerateInstanceLayerProperties(),
                 "vkEnumerateInstanceLayerProperties");
    const bool has_layer =
        avail_layers.has_value() &&
        std::ranges::any_of(
            *avail_layers, [](const vk::LayerProperties& layer) -> bool {
              return strcmp(layer.layerName.data(), kValidationLayerName) == 0;
            });
    if (has_layer && has_debug_ext) {
      layers.push_back(kValidationLayerName);
      enable_debug_messenger = true;
      LOG(INFO) << "Enabling Vulkan validation layer for video encode";
    } else {
      LOG(WARNING) << "CUTTLEFISH_VULKAN_VALIDATION=1 requested, but "
                   << kValidationLayerName << " or "
                   << VK_EXT_DEBUG_UTILS_EXTENSION_NAME << " is unavailable";
    }
  }

  const vk::ApplicationInfo app_info{
      .pApplicationName = "Cuttlefish",
      .applicationVersion = 1,
      .pEngineName = "Cuttlefish",
      .engineVersion = 1,
      .apiVersion = kVulkanApiVersion,
  };
  const vk::InstanceCreateInfo create_info{
      .pApplicationInfo = &app_info,
      .enabledLayerCount = static_cast<uint32_t>(layers.size()),
      .ppEnabledLayerNames = layers.empty() ? nullptr : layers.data(),
      .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
      .ppEnabledExtensionNames =
          extensions.empty() ? nullptr : extensions.data(),
  };

  vk::raii::Instance instance = CF_EXPECT(
      VkExpect(vk_ctx.createInstance(create_info), "vkCreateInstance"));
  std::optional<vk::raii::DebugUtilsMessengerEXT> debug_messenger;
  if (enable_debug_messenger) {
    vk::DebugUtilsMessageSeverityFlagsEXT severity =
        vk::DebugUtilsMessageSeverityFlagBitsEXT::eError |
        vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning;
    if (VLOG_IS_ON(1)) {
      severity |= vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo;
    }
    const vk::DebugUtilsMessengerCreateInfoEXT debug_info{
        .messageSeverity = severity,
        .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral,
        .pfnUserCallback = &VulkanDebugCallback,
    };
    debug_messenger =
        CF_EXPECT(VkExpect(instance.createDebugUtilsMessengerEXT(debug_info),
                           "vkCreateDebugUtilsMessengerEXT"));
  }
  return InstanceWithDebug{
      .instance = std::move(instance),
      .debug_messenger = std::move(debug_messenger),
      .debug_utils_enabled = has_debug_ext,
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::Device> CreateDevice(
    const SelectedDevice& selected) {
  std::vector<vk::DeviceQueueCreateInfo> queue_infos;
  queue_infos.push_back(vk::DeviceQueueCreateInfo{
      .queueFamilyIndex = selected.encode_queue_family,
      .queueCount = 1,
      .pQueuePriorities = &kQueuePriority,
  });
  if (selected.compute_queue_family != selected.encode_queue_family) {
    queue_infos.push_back(vk::DeviceQueueCreateInfo{
        .queueFamilyIndex = selected.compute_queue_family,
        .queueCount = 1,
        .pQueuePriorities = &kQueuePriority,
    });
  }

  vk::StructureChain<vk::DeviceCreateInfo, vk::PhysicalDeviceFeatures2,
                     vk::PhysicalDeviceSamplerYcbcrConversionFeatures,
                     vk::PhysicalDeviceSynchronization2Features,
                     vk::PhysicalDeviceTimelineSemaphoreFeatures,
                     vk::PhysicalDeviceVideoEncodeAV1FeaturesKHR>
      device_chain{
          vk::DeviceCreateInfo{
              .queueCreateInfoCount = static_cast<uint32_t>(queue_infos.size()),
              .pQueueCreateInfos = queue_infos.data(),
              .enabledExtensionCount =
                  static_cast<uint32_t>(std::size(kRequiredDeviceExtensions)),
              .ppEnabledExtensionNames = kRequiredDeviceExtensions,
          },
          vk::PhysicalDeviceFeatures2{},
          vk::PhysicalDeviceSamplerYcbcrConversionFeatures{
              .samplerYcbcrConversion =
                  selected.sampler_ycbcr_conversion ? vk::True : vk::False,
          },
          vk::PhysicalDeviceSynchronization2Features{
              .synchronization2 = vk::True,
          },
          vk::PhysicalDeviceTimelineSemaphoreFeatures{
              .timelineSemaphore =
                  selected.av1_capabilities.supports_timeline_semaphore
                      ? vk::True
                      : vk::False,
          },
          vk::PhysicalDeviceVideoEncodeAV1FeaturesKHR{
              .videoEncodeAV1 = vk::True,
          },
  };

  return CF_EXPECT(
      VkExpect(selected.physical_device.createDevice(device_chain.get()),
               "vkCreateDevice"));
}

}  // namespace

vk::VideoProfileInfoKHR ToCppVideoProfile(
    const VkVideoProfileInfoKHR& profile) {
  return vk::VideoProfileInfoKHR{
      .pNext = profile.pNext,
      .videoCodecOperation = static_cast<vk::VideoCodecOperationFlagBitsKHR>(
          profile.videoCodecOperation),
      .chromaSubsampling = static_cast<vk::VideoChromaSubsamplingFlagsKHR>(
          profile.chromaSubsampling),
      .lumaBitDepth =
          static_cast<vk::VideoComponentBitDepthFlagsKHR>(profile.lumaBitDepth),
      .chromaBitDepth = static_cast<vk::VideoComponentBitDepthFlagsKHR>(
          profile.chromaBitDepth),
  };
}

VkObjectPath::VkObjectPath(std::string root) : path_(std::move(root)) {}

VkObjectPath VkObjectPath::operator/(std::string_view leaf) const {
  return VkObjectPath(absl::StrCat(path_, "/", leaf));
}

VkObjectPath VkObjectPath::Indexed(std::string_view leaf, size_t index) const {
  return *this / absl::StrCat(leaf, index);
}

VulkanVideoDevice::GuardedQueue::GuardedQueue(vk::raii::Queue queue,
                                              std::shared_ptr<std::mutex> mutex)
    : queue_(std::move(queue)), mutex_(std::move(mutex)) {}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanVideoDevice::GuardedQueue::Submit2(const vk::SubmitInfo2& submit_info,
                                         vk::Fence fence) {
  const std::lock_guard<std::mutex> lock(*mutex_);
  return VkExpect(queue_.submit2(submit_info, fence), "vkQueueSubmit2");
}

Result<std::shared_ptr<VulkanVideoDevice>> VulkanVideoDevice::Get() {
  // Intentionally leaked (NoDestructor pattern) so the device created during
  // probing stays alive for subsequent sessions (stable handles, no repeated
  // vkCreateInstance cost) and avoids static destruction order issues on exit.
  static std::mutex* const mutex = new std::mutex();
  static std::shared_ptr<VulkanVideoDevice>* const instance =
      new std::shared_ptr<VulkanVideoDevice>();

  const std::lock_guard<std::mutex> lock(*mutex);

  if (*instance != nullptr) {
    return *instance;
  }
  std::shared_ptr<VulkanVideoDevice> created = CF_EXPECT(Create());
  *instance = created;
  return created;
}  // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::shared_ptr<VulkanVideoDevice>>
VulkanVideoDevice::Create() {
  const PFN_vkGetInstanceProcAddr get_instance_proc_addr =
      CF_EXPECT(TryLoadVulkan());
  vk::raii::Context vk_ctx(get_instance_proc_addr);

  InstanceWithDebug inst = CF_EXPECT(CreateInstance(vk_ctx));
  SelectedDevice selected = CF_EXPECT(SelectPhysicalDevice(inst.instance));
  vk::raii::Device device = CF_EXPECT(CreateDevice(selected));

  vk::raii::Queue encode_vk_queue =
      device.getQueue(selected.encode_queue_family, 0);
  vk::raii::Queue compute_vk_queue =
      device.getQueue(selected.compute_queue_family, 0);

  std::shared_ptr<std::mutex> encode_mutex = std::make_shared<std::mutex>();
  std::shared_ptr<std::mutex> compute_mutex =
      selected.compute_queue_family == selected.encode_queue_family
          ? encode_mutex
          : std::make_shared<std::mutex>();

  const vk::Queue encode_queue_handle = *encode_vk_queue;
  const vk::Queue compute_queue_handle = *compute_vk_queue;
  const bool shared_queue =
      selected.compute_queue_family == selected.encode_queue_family;

  VLOG(1) << "Vulkan video encode device: " << selected.name
          << " (encode queue family " << selected.encode_queue_family
          << ", compute queue family " << selected.compute_queue_family
          << ", timeline_semaphore="
          << selected.av1_capabilities.supports_timeline_semaphore
          << ", gpu_image_conversion="
          << selected.av1_capabilities.supports_gpu_image_conversion
          << ", debug_utils=" << inst.debug_utils_enabled << ")";

  std::shared_ptr<VulkanVideoDevice> video_device(new VulkanVideoDevice(
      std::move(vk_ctx), std::move(inst.instance),
      std::move(inst.debug_messenger), inst.debug_utils_enabled,
      std::move(selected.physical_device), std::move(selected.av1_capabilities),
      std::move(device), selected.encode_queue_family,
      selected.compute_queue_family,
      GuardedQueue(std::move(encode_vk_queue), std::move(encode_mutex)),
      GuardedQueue(std::move(compute_vk_queue), std::move(compute_mutex))));

  const VkObjectPath root("cf.av1");
  video_device->SetName(*video_device->device(), (root / "device").str());
  if (shared_queue) {
    video_device->SetName(encode_queue_handle,
                          (root / "encode_compute_queue").str());
  } else {
    video_device->SetName(encode_queue_handle, (root / "encode_queue").str());
    video_device->SetName(compute_queue_handle, (root / "compute_queue").str());
  }
  return video_device;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI VulkanVideoDevice::VulkanVideoDevice(
    vk::raii::Context vk_ctx, vk::raii::Instance instance,
    std::optional<vk::raii::DebugUtilsMessengerEXT> debug_messenger,
    bool debug_utils_enabled, vk::raii::PhysicalDevice physical_device,
    VulkanAv1Capabilities av1_capabilities, vk::raii::Device device,
    uint32_t encode_queue_family, uint32_t compute_queue_family,
    GuardedQueue encode_queue, GuardedQueue compute_queue)
    : vk_ctx_(std::move(vk_ctx)),
      instance_(std::move(instance)),
      debug_messenger_(std::move(debug_messenger)),
      debug_utils_enabled_(debug_utils_enabled),
      physical_device_(std::move(physical_device)),
      memory_properties_(physical_device_.getMemoryProperties()),
      av1_capabilities_(std::move(av1_capabilities)),
      device_(std::move(device)),
      encode_queue_family_(encode_queue_family),
      compute_queue_family_(compute_queue_family),
      encode_queue_(std::move(encode_queue)),
      compute_queue_(std::move(compute_queue)) {}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI VulkanVideoDevice::~VulkanVideoDevice() =
    default;

ABSL_ATTRIBUTE_NO_SANITIZE_CFI void VulkanVideoDevice::SetObjectName(
    vk::ObjectType object_type, uint64_t object_handle,
    std::string_view name) const {
  if (!debug_utils_enabled_ || object_handle == 0 ||
      device_.getDispatcher()->vkSetDebugUtilsObjectNameEXT == nullptr) {
    return;
  }
  const std::string owned(name);
  const vk::DebugUtilsObjectNameInfoEXT info{
      .objectType = object_type,
      .objectHandle = object_handle,
      .pObjectName = owned.c_str(),
  };
  (void)device_.setDebugUtilsObjectNameEXT(info);
}

Result<VulkanVideoDevice::MemoryTypeSelection>
VulkanVideoDevice::SelectMemoryType(uint32_t type_bits,
                                    vk::MemoryPropertyFlags required,
                                    vk::MemoryPropertyFlags preferred) const {
  auto find_with =
      [&](vk::MemoryPropertyFlags flags) -> std::optional<uint32_t> {
    for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; i++) {
      if ((type_bits & (1u << i)) == 0) {
        continue;
      }
      if ((memory_properties_.memoryTypes[i].propertyFlags & flags) == flags) {
        return i;
      }
    }
    return std::nullopt;
  };

  std::optional<uint32_t> type = find_with(required | preferred);
  if (!type.has_value()) {
    type = find_with(required);
  }
  CF_EXPECTF(type.has_value(), "No memory type with properties {:#x}",
             static_cast<uint32_t>(required));

  const vk::MemoryPropertyFlags flags =
      memory_properties_.memoryTypes[*type].propertyFlags;
  return MemoryTypeSelection{
      .index = *type,
      .host_coherent = (flags & vk::MemoryPropertyFlagBits::eHostCoherent) ==
                       vk::MemoryPropertyFlagBits::eHostCoherent,
  };
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::Semaphore>
VulkanVideoDevice::CreateBinarySemaphore(const VkObjectPath& path) const {
  const vk::SemaphoreCreateInfo info{};
  return Named(device_.createSemaphore(info), "vkCreateSemaphore", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::Semaphore>
VulkanVideoDevice::CreateTimelineSemaphore(const VkObjectPath& path,
                                           uint64_t initial_value) const {
  CF_EXPECT(
      bool{av1_capabilities_.supports_timeline_semaphore},
      path.str() << ": timeline semaphores are not enabled on this device");
  const vk::StructureChain<vk::SemaphoreCreateInfo, vk::SemaphoreTypeCreateInfo>
      chain{
          vk::SemaphoreCreateInfo{},
          vk::SemaphoreTypeCreateInfo{
              .semaphoreType = vk::SemaphoreType::eTimeline,
              .initialValue = initial_value,
          },
  };
  return Named(device_.createSemaphore(chain.get()),
               "vkCreateSemaphore(timeline)", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::Fence>
VulkanVideoDevice::CreateFence(const VkObjectPath& path) const {
  const vk::FenceCreateInfo info{};
  return Named(device_.createFence(info), "vkCreateFence", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanVideoDevice::SubmitTransferBinary(vk::CommandBuffer cmd,
                                        vk::Semaphore signal_semaphore,
                                        vk::Fence signal_fence) {
  const vk::CommandBufferSubmitInfo cmd_info{.commandBuffer = cmd};
  const vk::SemaphoreSubmitInfo signal_info{
      .semaphore = signal_semaphore,
      .value = 0,
      .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
  };
  const vk::SubmitInfo2 submit_info{
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &cmd_info,
      .signalSemaphoreInfoCount = 1,
      .pSignalSemaphoreInfos = &signal_info,
  };
  return compute_queue_.Submit2(submit_info, signal_fence);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanVideoDevice::SubmitTransferTimeline(vk::CommandBuffer cmd,
                                          vk::Semaphore timeline_semaphore,
                                          uint64_t signal_value) {
  const vk::CommandBufferSubmitInfo cmd_info{.commandBuffer = cmd};
  const vk::SemaphoreSubmitInfo signal_info{
      .semaphore = timeline_semaphore,
      .value = signal_value,
      .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
  };
  const vk::SubmitInfo2 submit_info{
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &cmd_info,
      .signalSemaphoreInfoCount = 1,
      .pSignalSemaphoreInfos = &signal_info,
  };
  return compute_queue_.Submit2(submit_info, vk::Fence{});
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanVideoDevice::SubmitEncodeBinary(vk::CommandBuffer cmd,
                                      vk::Semaphore wait_semaphore,
                                      vk::PipelineStageFlags2 wait_stage,
                                      vk::Fence signal_fence) {
  const vk::CommandBufferSubmitInfo cmd_info{.commandBuffer = cmd};
  const vk::SemaphoreSubmitInfo wait_info{
      .semaphore = wait_semaphore,
      .value = 0,
      .stageMask = wait_stage,
  };
  const bool has_wait = static_cast<bool>(wait_semaphore);
  const vk::SubmitInfo2 submit_info{
      .waitSemaphoreInfoCount = has_wait ? 1u : 0u,
      .pWaitSemaphoreInfos = has_wait ? &wait_info : nullptr,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &cmd_info,
  };
  return encode_queue_.Submit2(submit_info, signal_fence);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanVideoDevice::SubmitEncodeTimeline(vk::CommandBuffer cmd,
                                        vk::Semaphore timeline_semaphore,
                                        uint64_t wait_value,
                                        vk::PipelineStageFlags2 wait_stage,
                                        uint64_t signal_value) {
  const vk::CommandBufferSubmitInfo cmd_info{.commandBuffer = cmd};
  const vk::SemaphoreSubmitInfo wait_info{
      .semaphore = timeline_semaphore,
      .value = wait_value,
      .stageMask = wait_stage,
  };
  const vk::SemaphoreSubmitInfo signal_info{
      .semaphore = timeline_semaphore,
      .value = signal_value,
      .stageMask = vk::PipelineStageFlagBits2::eAllCommands,
  };
  const bool has_wait = wait_value != 0;
  const vk::SubmitInfo2 submit_info{
      .waitSemaphoreInfoCount = has_wait ? 1u : 0u,
      .pWaitSemaphoreInfos = has_wait ? &wait_info : nullptr,
      .commandBufferInfoCount = 1,
      .pCommandBufferInfos = &cmd_info,
      .signalSemaphoreInfoCount = 1,
      .pSignalSemaphoreInfos = &signal_info,
  };
  return encode_queue_.Submit2(submit_info, vk::Fence{});
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VulkanVideoDevice::WaitFences(
    std::span<const vk::Fence> fences, uint64_t timeout_ns) const {
  if (fences.empty()) {
    return {};
  }
  const vk::ArrayProxy<const vk::Fence> proxy(
      static_cast<uint32_t>(fences.size()), fences.data());
  return VkExpect(device_.waitForFences(proxy, vk::True, timeout_ns),
                  "vkWaitForFences");
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VulkanVideoDevice::ResetFences(
    std::span<const vk::Fence> fences) const {
  if (fences.empty()) {
    return {};
  }
  const vk::ArrayProxy<const vk::Fence> proxy(
      static_cast<uint32_t>(fences.size()), fences.data());
  return VkExpect(device_.resetFences(proxy), "vkResetFences");
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VulkanVideoDevice::WaitTimeline(
    vk::Semaphore timeline_semaphore, uint64_t value,
    uint64_t timeout_ns) const {
  const vk::SemaphoreWaitInfo wait_info{
      .semaphoreCount = 1,
      .pSemaphores = &timeline_semaphore,
      .pValues = &value,
  };
  return VkExpect(device_.waitSemaphores(wait_info, timeout_ns),
                  "vkWaitSemaphores");
}

}  // namespace cuttlefish
