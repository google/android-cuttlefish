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

#include "cuttlefish/host/libs/gpu/vulkan_av1_pipeline.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/base/attributes.h"
#include "absl/log/log.h"
#include "absl/strings/str_format.h"
#include "vk_video/vulkan_video_codec_av1std_encode.h"
#include "vulkan/vulkan.hpp"
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_raii.hpp"

#include "cuttlefish/host/libs/gpu/vulkan_av1_config.h"
#include "cuttlefish/host/libs/gpu/vulkan_av1_syntax.h"
#include "cuttlefish/host/libs/gpu/vulkan_frame_sync.h"
#include "cuttlefish/host/libs/gpu/vulkan_resources.h"
#include "cuttlefish/host/libs/gpu/vulkan_video_device.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr uint32_t kMaxActiveReferencePictures = 1;

// Minimum bitstream output buffer size (1 MiB) so small frames at high target
// bitrates or complex key frames do not overflow the output buffer.
constexpr vk::DeviceSize kMinBitstreamBufferSize = 1024ull * 1024ull;

// Predictive frames reported as still pending where the driver requires a
// count. The stream has no fixed group structure, so more inter frames are
// always pending.
constexpr uint32_t kGopRemainingPredictive = 60;

// Fixed per-command-buffer image layout contracts:
//   input: [transfer cmd] Undefined -> kInputAfterCopy
//          [encode cmd]   kInputAfterCopy -> kInputForEncode
//   dpb:   [init cmd]     Undefined -> kDpb (steady state thereafter)
namespace layouts {
constexpr vk::ImageLayout kInputAfterCopy =
    vk::ImageLayout::eTransferDstOptimal;
constexpr vk::ImageLayout kInputForEncode = vk::ImageLayout::eVideoEncodeSrcKHR;
constexpr vk::ImageLayout kDpb = vk::ImageLayout::eVideoEncodeDpbKHR;
}  // namespace layouts

// Named Synchronization2 stage/access scopes paired with `layouts::`.
namespace scopes {
constexpr VkSyncScope kNothing{
    .stage = vk::PipelineStageFlagBits2::eNone,
    .access = vk::AccessFlagBits2::eNone,
};
constexpr VkSyncScope kCopyWrite{
    .stage = vk::PipelineStageFlagBits2::eCopy,
    .access = vk::AccessFlagBits2::eTransferWrite,
};
// Chains directly onto SubmitFrame's encode semaphore wait stage.
constexpr VkSyncScope kEncodeWait{
    .stage = vk::PipelineStageFlagBits2::eVideoEncodeKHR,
    .access = vk::AccessFlagBits2::eNone,
};
constexpr VkSyncScope kEncodeRead{
    .stage = vk::PipelineStageFlagBits2::eVideoEncodeKHR,
    .access = vk::AccessFlagBits2::eVideoEncodeReadKHR,
};
constexpr VkSyncScope kEncodeWrite{
    .stage = vk::PipelineStageFlagBits2::eVideoEncodeKHR,
    .access = vk::AccessFlagBits2::eVideoEncodeWriteKHR,
};
constexpr VkSyncScope kEncodeReadWrite{
    .stage = vk::PipelineStageFlagBits2::eVideoEncodeKHR,
    .access = vk::AccessFlagBits2::eVideoEncodeReadKHR |
              vk::AccessFlagBits2::eVideoEncodeWriteKHR,
};
constexpr VkSyncScope kHostRead{
    .stage = vk::PipelineStageFlagBits2::eHost,
    .access = vk::AccessFlagBits2::eHostRead,
};
}  // namespace scopes

uint64_t Nv12FrameSize(VkExtent2D extent) {
  return static_cast<uint64_t>(extent.width) * extent.height * 3 / 2;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::vector<vk::raii::DeviceMemory>>
BindVideoSessionMemory(const VulkanVideoDevice& device,
                       const vk::raii::VideoSessionKHR& session,
                       const VkObjectPath& session_path) {
  const std::vector<vk::VideoSessionMemoryRequirementsKHR> requirements =
      CF_EXPECTF(VkExpect(session.getMemoryRequirements(),
                          "vkGetVideoSessionMemoryRequirementsKHR"),
                 "{}", session_path.str());

  std::vector<vk::raii::DeviceMemory> memory;
  memory.reserve(requirements.size());
  std::vector<vk::BindVideoSessionMemoryInfoKHR> binds;
  binds.reserve(requirements.size());

  for (const vk::VideoSessionMemoryRequirementsKHR& req : requirements) {
    vk::raii::DeviceMemory allocated = CF_EXPECT(AllocateDeviceMemory(
        device, req.memoryRequirements, vk::MemoryPropertyFlags{},
        vk::MemoryPropertyFlagBits::eDeviceLocal,
        session_path.Indexed("mem", req.memoryBindIndex)));
    binds.push_back(vk::BindVideoSessionMemoryInfoKHR{
        .memoryBindIndex = req.memoryBindIndex,
        .memory = *allocated,
        .memoryOffset = 0,
        .memorySize = req.memoryRequirements.size,
    });
    memory.emplace_back(std::move(allocated));
  }

  if (!binds.empty()) {
    CF_EXPECTF(
        VkExpect(session.bindMemory(binds), "vkBindVideoSessionMemoryKHR"),
        "{}", session_path.str());
  }
  return memory;
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::VideoSessionKHR>
CreateVideoSession(const VulkanVideoDevice& device,
                   const VulkanAv1EncodeConfig& config,
                   const vk::VideoProfileInfoKHR& cpp_profile,
                   const VkObjectPath& path) {
  vk::ExtensionProperties std_header_version{};
  strncpy(std_header_version.extensionName.data(),
          VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_EXTENSION_NAME,
          std_header_version.extensionName.size() - 1);
  std_header_version.specVersion =
      VK_STD_VULKAN_VIDEO_CODEC_AV1_ENCODE_SPEC_VERSION;

  const vk::StructureChain<vk::VideoSessionCreateInfoKHR,
                           vk::VideoEncodeAV1SessionCreateInfoKHR>
      chain{
          vk::VideoSessionCreateInfoKHR{
              .queueFamilyIndex = device.encode_queue_family(),
              .pVideoProfile = &cpp_profile,
              .pictureFormat = static_cast<vk::Format>(kVulkanAv1EncodeFormat),
              .maxCodedExtent = vk::Extent2D{config.coded_extent.width,
                                             config.coded_extent.height},
              .referencePictureFormat =
                  static_cast<vk::Format>(kVulkanAv1EncodeFormat),
              .maxDpbSlots = config.dpb_slots,
              .maxActiveReferencePictures = std::min(
                  kMaxActiveReferencePictures,
                  device.av1_capabilities().max_active_reference_pictures),
              .pStdHeaderVersion = &std_header_version,
          },
          vk::VideoEncodeAV1SessionCreateInfoKHR{
              .useMaxLevel = vk::True,
              .maxLevel = config.level,
          },
  };

  return device.Named(device.device().createVideoSessionKHR(chain.get()),
                      "vkCreateVideoSessionKHR", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::VideoSessionParametersKHR>
CreateSessionParameters(const VulkanVideoDevice& device,
                        const VulkanAv1EncodeConfig& config,
                        vk::VideoSessionKHR session, const VkObjectPath& path) {
  const Av1SequenceHeaderInfo sequence_header(config);

  const vk::StructureChain<vk::VideoSessionParametersCreateInfoKHR,
                           vk::VideoEncodeAV1SessionParametersCreateInfoKHR,
                           vk::VideoEncodeQualityLevelInfoKHR>
      chain{
          vk::VideoSessionParametersCreateInfoKHR{
              .videoSession = session,
          },
          vk::VideoEncodeAV1SessionParametersCreateInfoKHR{
              .pStdSequenceHeader = &sequence_header.sequence_header(),
              .pStdDecoderModelInfo = nullptr,
              .stdOperatingPointCount = 1,
              .pStdOperatingPoints = &sequence_header.operating_point(),
          },
          vk::VideoEncodeQualityLevelInfoKHR{
              .qualityLevel = config.quality_level,
          },
  };

  return device.Named(
      device.device().createVideoSessionParametersKHR(chain.get()),
      "vkCreateVideoSessionParametersKHR", path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<std::vector<uint8_t>> FetchSequenceHeader(
    const VulkanVideoDevice& device, vk::VideoSessionParametersKHR parameters) {
  const vk::VideoEncodeSessionParametersGetInfoKHR get_info{
      .videoSessionParameters = parameters,
  };
  auto [feedback, sequence_header] = CF_EXPECT(
      VkExpect(device.device().getEncodedVideoSessionParametersKHR(get_info),
               "vkGetEncodedVideoSessionParametersKHR"));
  CF_EXPECT_GT(sequence_header.size(), 0u,
               "Driver returned an empty sequence header");

  VLOG(1) << "Vulkan AV1 sequence header: " << sequence_header.size()
          << " bytes, driver overrides " << (feedback.hasOverrides == vk::True);
  return sequence_header;
}

Result<VulkanImage> CreateDpbImage(
    const std::shared_ptr<VulkanVideoDevice>& device,
    const VulkanAv1EncodeConfig& config,
    const vk::VideoProfileListInfoKHR& profile_list, const VkObjectPath& path) {
  const uint32_t queue_family = device->encode_queue_family();
  const vk::ImageCreateInfo image_info{
      .pNext = &profile_list,
      .imageType = vk::ImageType::e2D,
      .format = static_cast<vk::Format>(kVulkanAv1EncodeFormat),
      .extent = {config.coded_extent.width, config.coded_extent.height, 1},
      .mipLevels = 1,
      .arrayLayers = config.dpb_slots,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eOptimal,
      .usage = static_cast<vk::ImageUsageFlags>(kVulkanAv1DpbImageUsage),
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  return VulkanImage::Create(device, image_info, vk::ImageViewType::e2DArray,
                             config.dpb_slots, path);
}

Result<VulkanImage> CreateInputImage(
    const std::shared_ptr<VulkanVideoDevice>& device,
    const VulkanAv1EncodeConfig& config,
    const vk::VideoProfileListInfoKHR& profile_list, const VkObjectPath& path) {
  // The compute family fills the image and the encode family reads it.
  // Concurrent access avoids per-frame queue family ownership transfers.
  const std::array<uint32_t, 2> queue_families = {
      device->encode_queue_family(),
      device->compute_queue_family(),
  };
  const uint32_t queue_family_count =
      queue_families[0] != queue_families[1] ? 2 : 1;

  const vk::ImageCreateInfo image_info{
      .pNext = &profile_list,
      .imageType = vk::ImageType::e2D,
      .format = static_cast<vk::Format>(kVulkanAv1EncodeFormat),
      .extent = {config.coded_extent.width, config.coded_extent.height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = vk::SampleCountFlagBits::e1,
      .tiling = vk::ImageTiling::eOptimal,
      .usage = static_cast<vk::ImageUsageFlags>(kVulkanAv1InputImageUsage),
      .sharingMode = queue_family_count > 1 ? vk::SharingMode::eConcurrent
                                            : vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = queue_family_count,
      .pQueueFamilyIndices = queue_families.data(),
      .initialLayout = vk::ImageLayout::eUndefined,
  };
  return VulkanImage::Create(device, image_info, vk::ImageViewType::e2D, 1,
                             path);
}

Result<MappedVulkanBuffer> CreateStagingBuffer(
    const std::shared_ptr<VulkanVideoDevice>& device,
    const VulkanAv1EncodeConfig& config, const VkObjectPath& path) {
  const uint32_t queue_family = device->compute_queue_family();
  const vk::BufferCreateInfo buffer_info{
      .size = Nv12FrameSize(config.coded_extent),
      .usage = vk::BufferUsageFlagBits::eTransferSrc,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
  };
  return MappedVulkanBuffer::Create(
      device, buffer_info, VulkanHostAccess::kUploadWriteCombined, path);
}

Result<MappedVulkanBuffer> CreateBitstreamBuffer(
    const std::shared_ptr<VulkanVideoDevice>& device,
    const VulkanAv1EncodeConfig& config,
    const vk::VideoProfileListInfoKHR& profile_list, const VkObjectPath& path) {
  const uint32_t queue_family = device->encode_queue_family();
  const vk::DeviceSize raw_size = std::max<vk::DeviceSize>(
      Nv12FrameSize(config.coded_extent), kMinBitstreamBufferSize);
  const vk::DeviceSize alignment = std::max<vk::DeviceSize>(
      1, device->av1_capabilities().min_bitstream_buffer_size_alignment);
  const vk::DeviceSize aligned_size =
      ((raw_size + alignment - 1) / alignment) * alignment;

  const vk::BufferCreateInfo buffer_info{
      .pNext = &profile_list,
      .size = aligned_size,
      .usage = vk::BufferUsageFlagBits::eVideoEncodeDstKHR,
      .sharingMode = vk::SharingMode::eExclusive,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &queue_family,
  };
  return MappedVulkanBuffer::Create(device, buffer_info,
                                    VulkanHostAccess::kReadbackCached, path);
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<vk::raii::QueryPool>
CreateFeedbackQueryPool(const VulkanVideoDevice& device,
                        const vk::VideoProfileInfoKHR& cpp_profile,
                        const VkObjectPath& path) {
  const vk::QueryPoolVideoEncodeFeedbackCreateInfoKHR feedback_info{
      .pNext = &cpp_profile,
      .encodeFeedbackFlags =
          vk::VideoEncodeFeedbackFlagBitsKHR::eBitstreamBufferOffset |
          vk::VideoEncodeFeedbackFlagBitsKHR::eBitstreamBytesWritten,
  };
  const vk::QueryPoolCreateInfo query_pool_info{
      .pNext = &feedback_info,
      .queryType = vk::QueryType::eVideoEncodeFeedbackKHR,
      .queryCount = 1,
  };
  return device.Named(device.device().createQueryPool(query_pool_info),
                      "vkCreateQueryPool", path);
}

Result<VulkanAv1FrameSlot> CreateFrameSlot(
    const std::shared_ptr<VulkanVideoDevice>& device,
    const VulkanAv1EncodeConfig& config,
    const vk::VideoProfileInfoKHR& cpp_profile,
    const vk::VideoProfileListInfoKHR& profile_list,
    const VkObjectPath& slot_path) {
  return VulkanAv1FrameSlot{
      .path = slot_path,
      .input = CF_EXPECT(
          CreateInputImage(device, config, profile_list, slot_path / "input")),
      .staging =
          CF_EXPECT(CreateStagingBuffer(device, config, slot_path / "staging")),
      .output = CF_EXPECT(CreateBitstreamBuffer(device, config, profile_list,
                                                slot_path / "bitstream")),
      .query_pool = CF_EXPECT(CreateFeedbackQueryPool(
          *device, cpp_profile, slot_path / "feedback_query")),
      .transfer_cmd = CF_EXPECT(VulkanCommandSlot::Create(
          device, device->compute_queue_family(), slot_path / "transfer")),
      .encode_cmd = CF_EXPECT(VulkanCommandSlot::Create(
          device, device->encode_queue_family(), slot_path / "encode")),
      .sync = CF_EXPECT(FrameSyncTracker::Create(
          device, config.use_timeline_semaphore, slot_path)),
      .nv12_scratch = std::vector<uint8_t>(Nv12FrameSize(config.coded_extent)),
  };
}

std::vector<vk::VideoPictureResourceInfoKHR> DpbPictureResources(
    const VulkanImage& dpb_image, VkExtent2D coded_extent) {
  std::vector<vk::VideoPictureResourceInfoKHR> resources;
  resources.reserve(dpb_image.layer_count());
  for (uint32_t slot = 0; slot < dpb_image.layer_count(); slot++) {
    resources.push_back(vk::VideoPictureResourceInfoKHR{
        .codedOffset = {0, 0},
        .codedExtent = {coded_extent.width, coded_extent.height},
        .baseArrayLayer = slot,
        .imageViewBinding = dpb_image.view(),
    });
  }
  return resources;
}

std::vector<vk::VideoReferenceSlotInfoKHR> BeginSlots(
    const std::vector<vk::VideoPictureResourceInfoKHR>& dpb_resources,
    std::optional<int32_t> reference_slot) {
  std::vector<vk::VideoReferenceSlotInfoKHR> slots;
  slots.reserve(dpb_resources.size());
  for (size_t slot = 0; slot < dpb_resources.size(); slot++) {
    // Only the slot this frame predicts from is named as active; the one
    // being reconstructed into is bound as a resource and takes its slot
    // index from the setup slot of the encode command.
    slots.push_back(vk::VideoReferenceSlotInfoKHR{
        .slotIndex = reference_slot == static_cast<int32_t>(slot)
                         ? static_cast<int32_t>(slot)
                         : -1,
        .pPictureResource = &dpb_resources[slot],
    });
  }
  return slots;
}

// The two planes of an NV12 frame of `coded_extent` as they lie in a buffer,
// luma first and the interleaved chroma after it, each tightly packed.
std::array<vk::BufferImageCopy, 2> Nv12PlaneCopyRegions(
    VkExtent2D coded_extent) {
  return {
      vk::BufferImageCopy{
          .bufferOffset = 0,
          .bufferRowLength = 0,
          .bufferImageHeight = 0,
          .imageSubresource =
              {
                  .aspectMask = vk::ImageAspectFlagBits::ePlane0,
                  .mipLevel = 0,
                  .baseArrayLayer = 0,
                  .layerCount = 1,
              },
          .imageOffset = {0, 0, 0},
          .imageExtent = {coded_extent.width, coded_extent.height, 1},
      },
      vk::BufferImageCopy{
          .bufferOffset = static_cast<vk::DeviceSize>(coded_extent.width) *
                          coded_extent.height,
          .bufferRowLength = 0,
          .bufferImageHeight = 0,
          .imageSubresource =
              {
                  .aspectMask = vk::ImageAspectFlagBits::ePlane1,
                  .mipLevel = 0,
                  .baseArrayLayer = 0,
                  .layerCount = 1,
              },
          .imageOffset = {0, 0, 0},
          .imageExtent = {coded_extent.width / 2, coded_extent.height / 2, 1},
      },
  };
}

}  // namespace

Result<VulkanAv1Pipeline> VulkanAv1Pipeline::Create(
    std::shared_ptr<VulkanVideoDevice> device,
    const VulkanAv1EncodeConfig& config) {
  CF_EXPECT_NE(device, nullptr, "VulkanVideoDevice must not be null");
  static std::atomic<uint32_t> next_session_id{0};
  const VkObjectPath root(absl::StrFormat(
      "cf.av1#%u", next_session_id.fetch_add(1, std::memory_order_relaxed)));

  const Av1EncodeProfile profile;
  const vk::VideoProfileInfoKHR cpp_profile = ToCppVideoProfile(profile.info());
  const vk::VideoProfileListInfoKHR profile_list{
      .profileCount = 1,
      .pProfiles = &cpp_profile,
  };

  const VkObjectPath session_path = root / "session";
  vk::raii::VideoSessionKHR video_session =
      CF_EXPECT(CreateVideoSession(*device, config, cpp_profile, session_path));
  std::vector<vk::raii::DeviceMemory> video_session_memory =
      CF_EXPECT(BindVideoSessionMemory(*device, video_session, session_path));
  vk::raii::VideoSessionParametersKHR session_parameters =
      CF_EXPECT(CreateSessionParameters(*device, config, *video_session,
                                        root / "params"));
  std::vector<uint8_t> sequence_header =
      CF_EXPECT(FetchSequenceHeader(*device, *session_parameters));

  std::vector<VulkanAv1FrameSlot> frame_slots;
  frame_slots.reserve(config.in_flight_slots);
  for (uint32_t i = 0; i < config.in_flight_slots; i++) {
    frame_slots.emplace_back(CF_EXPECT(CreateFrameSlot(
        device, config, cpp_profile, profile_list, root.Indexed("slot", i))));
  }

  return VulkanAv1Pipeline(
      device, root, config, std::move(video_session_memory),
      std::move(video_session), std::move(session_parameters),
      std::move(sequence_header),
      CF_EXPECT(CreateDpbImage(device, config, profile_list, root / "dpb")),
      CF_EXPECT(VulkanCommandSlot::Create(device, device->encode_queue_family(),
                                          root / "control")),
      CF_EXPECT(FrameSyncTracker::Create(device, config.use_timeline_semaphore,
                                         root / "control")),
      Av1DpbPingPong(config.dpb_slots), std::move(frame_slots));
}

VulkanAv1Pipeline::VulkanAv1Pipeline(
    std::shared_ptr<VulkanVideoDevice> device, VkObjectPath path,
    VulkanAv1EncodeConfig config,
    std::vector<vk::raii::DeviceMemory> video_session_memory,
    vk::raii::VideoSessionKHR video_session,
    vk::raii::VideoSessionParametersKHR session_parameters,
    std::vector<uint8_t> sequence_header, VulkanImage dpb_image,
    VulkanCommandSlot control_cmd, FrameSyncTracker control_sync,
    Av1DpbPingPong dpb, std::vector<VulkanAv1FrameSlot> frame_slots)
    : device_(std::move(device)),
      path_(std::move(path)),
      config_(config),
      video_session_memory_(std::move(video_session_memory)),
      video_session_(std::move(video_session)),
      session_parameters_(std::move(session_parameters)),
      sequence_header_(std::move(sequence_header)),
      dpb_image_(std::move(dpb_image)),
      control_cmd_(std::move(control_cmd)),
      control_sync_(std::move(control_sync)),
      dpb_(std::move(dpb)),
      frame_slots_(std::move(frame_slots)) {}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VulkanAv1Pipeline::RecordInit(
    VulkanRateControlState initial_rate, ControlSerial control_serial) {
  ScopedCommandRecorder recorder = CF_EXPECT(
      control_cmd_.BeginOneTime(absl::StrFormat("%v", control_serial)));

  // Transition the DPB image into VIDEO_ENCODE_DPB_KHR, discarding any prior
  // contents on startup or recovery reset.
  dpb_image_.RecordTransition(recorder.cmd(), vk::ImageLayout::eUndefined,
                              layouts::kDpb, scopes::kNothing,
                              scopes::kEncodeReadWrite);

  {
    const vk::VideoBeginCodingInfoKHR begin_coding{
        .videoSession = *video_session_,
        .videoSessionParameters = *session_parameters_,
    };
    const ScopedVideoCoding coding(recorder.cmd(), begin_coding);

    const vk::VideoCodingControlInfoKHR reset_control{
        .flags = vk::VideoCodingControlFlagBitsKHR::eReset,
    };
    recorder.cmd().controlVideoCodingKHR(reset_control);

    // A reset leaves the session at quality level zero, so re-apply the level
    // that the session parameters were created for.
    if (config_.quality_level != 0) {
      const vk::StructureChain<vk::VideoCodingControlInfoKHR,
                               vk::VideoEncodeQualityLevelInfoKHR>
          quality_chain{
              vk::VideoCodingControlInfoKHR{
                  .flags =
                      vk::VideoCodingControlFlagBitsKHR::eEncodeQualityLevel,
              },
              vk::VideoEncodeQualityLevelInfoKHR{
                  .qualityLevel = config_.quality_level,
              },
      };
      recorder.cmd().controlVideoCodingKHR(quality_chain.get());
    }

    const VulkanRateControlChain initial_rc(config_, initial_rate);
    const vk::VideoCodingControlInfoKHR rate_control_command{
        .pNext = &initial_rc.info(),
        .flags = vk::VideoCodingControlFlagBitsKHR::eEncodeRateControl,
    };
    recorder.cmd().controlVideoCodingKHR(rate_control_command);
  }

  return recorder.End();
}

Result<void> VulkanAv1Pipeline::SubmitInit(ControlSerial control_serial) {
  return control_sync_.SubmitControl(control_cmd_.handle(), control_serial);
}

Result<void> VulkanAv1Pipeline::RecordFrame(size_t slot_index,
                                            const Av1FramePlan& plan) {
  CF_EXPECT(RecordStagingCopy(slot_index, plan.serial));
  return RecordEncode(slot_index, plan);
}

Result<void> VulkanAv1Pipeline::SubmitFrame(size_t slot_index,
                                            const Av1FramePlan& plan) {
  VulkanAv1FrameSlot& frame_slot = frame_slots_[slot_index];
  CF_EXPECT(frame_slot.sync.SubmitTransfer(frame_slot.transfer_cmd.handle(),
                                           plan.serial));
  CF_EXPECT(frame_slot.sync.SubmitEncode(
      frame_slot.encode_cmd.handle(), scopes::kEncodeWait.stage, plan.serial));
  return {};
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void>
VulkanAv1Pipeline::RecordStagingCopy(size_t slot_index,
                                     FrameSerial frame_serial) {
  VulkanAv1FrameSlot& frame_slot = frame_slots_[slot_index];
  ScopedCommandRecorder recorder =
      CF_EXPECT(frame_slot.transfer_cmd.BeginOneTime(
          absl::StrFormat("%v", frame_serial)));

  // The slot is acquired only after its prior GPU work has completed on the
  // host, and every texel is overwritten, so discard prior contents.
  frame_slot.input.RecordTransition(recorder.cmd(), vk::ImageLayout::eUndefined,
                                    layouts::kInputAfterCopy, scopes::kNothing,
                                    scopes::kCopyWrite);

  const std::array<vk::BufferImageCopy, 2> regions =
      Nv12PlaneCopyRegions(config_.coded_extent);
  recorder.cmd().copyBufferToImage(frame_slot.staging.buffer(),
                                   frame_slot.input.image(),
                                   layouts::kInputAfterCopy, regions);

  return recorder.End();
}

ABSL_ATTRIBUTE_NO_SANITIZE_CFI Result<void> VulkanAv1Pipeline::RecordEncode(
    size_t slot_index, const Av1FramePlan& plan) {
  VulkanAv1FrameSlot& frame_slot = frame_slots_[slot_index];
  ScopedCommandRecorder recorder = CF_EXPECT(frame_slot.encode_cmd.BeginOneTime(
      absl::StrFormat("%v %s", plan.serial, plan.key_frame ? "key" : "inter")));

  frame_slot.input.RecordTransition(recorder.cmd(), layouts::kInputAfterCopy,
                                    layouts::kInputForEncode,
                                    scopes::kEncodeWait, scopes::kEncodeRead);

  // Order pipelined back-to-back frames on the encode queue that share the
  // ping-pong DPB image. Only write accesses belong in srcAccessMask; WAR is
  // covered by the eVideoEncodeKHR -> eVideoEncodeKHR execution dependency.
  dpb_image_.RecordBarrier(recorder.cmd(), layouts::kDpb, scopes::kEncodeWrite,
                           scopes::kEncodeReadWrite);

  recorder.cmd().resetQueryPool(*frame_slot.query_pool, 0, 1);

  const int32_t setup_slot = dpb_.SetupSlot(plan.key_frame);
  const std::optional<int32_t> reference_slot =
      plan.key_frame ? std::nullopt : dpb_.ReferenceSlot();
  const std::vector<vk::VideoPictureResourceInfoKHR> dpb_resources =
      DpbPictureResources(dpb_image_, config_.coded_extent);
  const std::vector<vk::VideoReferenceSlotInfoKHR> begin_slots =
      BeginSlots(dpb_resources, reference_slot);

  {
    const VulkanRateControlChain active_chain(config_, plan.active_rate);
    const VkVideoEncodeAV1GopRemainingFrameInfoKHR gop_remaining = {
        .sType =
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_GOP_REMAINING_FRAME_INFO_KHR,
        .pNext = &active_chain.info(),
        .useGopRemainingFrames = VK_TRUE,
        .gopRemainingIntra = plan.key_frame ? 1u : 0u,
        .gopRemainingPredictive = kGopRemainingPredictive,
        .gopRemainingBipredictive = 0,
    };
    const bool needs_gop_remaining =
        IsPacedRateControlMode(config_.rate_control_mode) &&
        device_->av1_capabilities().requires_gop_remaining_frames;

    const vk::VideoBeginCodingInfoKHR begin_coding{
        .pNext = needs_gop_remaining
                     ? static_cast<const void*>(&gop_remaining)
                     : static_cast<const void*>(&active_chain.info()),
        .videoSession = *video_session_,
        .videoSessionParameters = *session_parameters_,
        .referenceSlotCount = static_cast<uint32_t>(begin_slots.size()),
        .pReferenceSlots = begin_slots.data(),
    };
    const ScopedVideoCoding coding(recorder.cmd(), begin_coding);

    if (plan.target_rate != plan.active_rate) {
      const VulkanRateControlChain pending_chain(config_, plan.target_rate);
      const vk::VideoCodingControlInfoKHR rate_control_command{
          .pNext = &pending_chain.info(),
          .flags = vk::VideoCodingControlFlagBitsKHR::eEncodeRateControl,
      };
      recorder.cmd().controlVideoCodingKHR(rate_control_command);
    }

    const Av1PictureInfo picture(config_, dpb_, plan.key_frame,
                                 plan.order_hint);
    const vk::VideoReferenceSlotInfoKHR setup_slot_info{
        .pNext = &picture.setup_slot_info(),
        .slotIndex = setup_slot,
        .pPictureResource = &dpb_resources[setup_slot],
    };
    std::optional<vk::VideoReferenceSlotInfoKHR> reference_slot_info;
    if (reference_slot.has_value()) {
      reference_slot_info = vk::VideoReferenceSlotInfoKHR{
          .pNext = &picture.reference_slot_info(),
          .slotIndex = *reference_slot,
          .pPictureResource = &dpb_resources[*reference_slot],
      };
    }

    const vk::VideoEncodeInfoKHR encode_info{
        .pNext = &picture.info(),
        .dstBuffer = frame_slot.output.buffer(),
        .dstBufferOffset = 0,
        .dstBufferRange = frame_slot.output.size(),
        .srcPictureResource =
            {
                .codedOffset = {0, 0},
                .codedExtent = {config_.coded_extent.width,
                                config_.coded_extent.height},
                .baseArrayLayer = 0,
                .imageViewBinding = frame_slot.input.view(),
            },
        .pSetupReferenceSlot = &setup_slot_info,
        .referenceSlotCount = reference_slot_info.has_value() ? 1u : 0u,
        .pReferenceSlots = reference_slot_info.has_value()
                               ? &reference_slot_info.value()
                               : nullptr,
        .precedingExternallyEncodedBytes = 0,
    };

    recorder.cmd().beginQuery(*frame_slot.query_pool, 0, {});
    recorder.cmd().encodeVideoKHR(encode_info);
    recorder.cmd().endQuery(*frame_slot.query_pool, 0);
  }

  // Make device video-encode writes to the output bitstream buffer visible to
  // host reads after the fence/timeline wait completes.
  frame_slot.output.RecordBarrier(recorder.cmd(), scopes::kEncodeWrite,
                                  scopes::kHostRead);

  return recorder.End();
}

}  // namespace cuttlefish
