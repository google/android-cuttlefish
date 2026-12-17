/*
 * Copyright (C) 2020 The Android Open Source Project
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

/*
 * TODO(b/384939093): PLEASE NOTE: The implemented here is in a WIP status.
 *
 * Currently the Composition algorithm implemented in
 * this module has a known limitation.  It uses IPC buffers in such a way where
 * it is currently possible for frames to be simultaneously
 * read and written from the same memory location.  It's therefore possible to
 * have some display artifacts as partial frames are read.  To remedy there is
 * follow-up work (documented in b/384939093) planned.
 */

#include "cuttlefish/host/libs/screen_connector/composition_manager.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "libyuv/planar_functions.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/screen_connector/ring_buffer_manager.h"
#include "cuttlefish/host/libs/screen_connector/video_frame_buffer.h"
#include "cuttlefish/host/libs/wayland/wayland_server_callbacks.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// Composites a tightly packed premultiplied-alpha RGBA/BGRA overlay onto an
// opaque base frame using Porter-Duff SrcOver:
// out_c = min(255, src_c + dst_c * (1 - a)).
//
// Wayland (wl_shm / zwp_linux_dmabuf), DRM/KMS (DRM_MODE_BLEND_PREMULTI),
// Android SurfaceFlinger/HWC, Skia, and Impeller all produce premultiplied
// scanout buffers (src_c = C * a). Multiplying src_c by a again causes
// double-premultiplication dark fringes on AA edges and mid-fade darkening on
// translucent overlays over bright base layers.
//
// Delegates to libyuv::ARGBBlend (SIMD-accelerated, safe in-place with
// dst == src_argb1, symmetric across RGBA/BGRA bytes 0..2, saturating on
// additive/super-luminous pixels, sets dst alpha to 255, and yields exact 255
// on white-over-white edges across all 256 alpha values).
void alpha_blend_layer(uint8_t* frame_pixels, size_t h, size_t w, size_t stride,
                       const uint8_t* overlay) {
  if (frame_pixels == nullptr || overlay == nullptr || w == 0 || h == 0) {
    return;
  }
  constexpr size_t kMaxLibyuvWidth =
      static_cast<size_t>(std::numeric_limits<int>::max() / 4);
  constexpr size_t kMaxLibyuvHeight =
      static_cast<size_t>(std::numeric_limits<int>::max());
  constexpr size_t kMaxLibyuvStride =
      static_cast<size_t>(std::numeric_limits<int>::max());
  if (w > kMaxLibyuvWidth || h > kMaxLibyuvHeight ||
      stride > kMaxLibyuvStride || stride < w * 4) {
    LOG(ERROR) << "alpha_blend_layer: invalid dimensions or stride (" << w
               << "x" << h << ", stride=" << stride << ")";
    return;
  }
  const int width = static_cast<int>(w);
  const int height = static_cast<int>(h);
  const int src_stride = width * 4;
  const int dst_stride = static_cast<int>(stride);
  libyuv::ARGBBlend(overlay, src_stride, frame_pixels, dst_stride, frame_pixels,
                    dst_stride, width, height);
}

std::map<int, std::vector<CompositionManager::DisplayOverlay>>
CompositionManager::ParseOverlays(std::vector<std::string> overlay_items) {
  std::map<int, std::vector<DisplayOverlay>> overlays;
  // This iterates the list of overlay tuples, entries are of the form x:y
  // where x is a vm index in the cluster, and y is a display
  // index within that vm.  Structured types are created as result.
  for (int display_index = 0; display_index < overlay_items.size();
       display_index++) {
    absl::string_view overlay_item =
        absl::StripAsciiWhitespace(overlay_items[display_index]);

    if (overlay_item.empty() || overlay_item == "_") {
      continue;
    }

    std::vector<DisplayOverlay>& display_overlays = overlays[display_index];

    std::vector<absl::string_view> overlay_list =
        absl::StrSplit(overlay_item, ' ');

    for (const auto& overlay_tuple_str : overlay_list) {
      std::vector<absl::string_view> overlay_tuple =
          absl::StrSplit(overlay_tuple_str, ':');

      DisplayOverlay docfg;

      if (overlay_tuple.size() == 2) {
        if (!(absl::SimpleAtoi(overlay_tuple[0], &docfg.src_vm_index) &&
              absl::SimpleAtoi(overlay_tuple[1], &docfg.src_display_index))) {
          LOG(FATAL) << "Failed to parse display overlay directive: "
                     << overlay_tuple_str;
        } else {
          display_overlays.push_back(docfg);
        }
      } else {
        LOG(FATAL) << "Failed to parse display overlay directive, not a tuple "
                      "of format x:y - "
                   << overlay_tuple_str;
      }
    }
  }
  return overlays;
}

CompositionManager::CompositionManager(
    int cluster_index, std::string& group_uuid,
    std::map<int, std::vector<DisplayOverlay>>& overlays)
    : display_ring_buffer_manager_(cluster_index - 1, group_uuid),
      cluster_index_(cluster_index - 1),
      group_uuid_(group_uuid),
      cfg_overlays_(overlays) {}

CompositionManager::~CompositionManager() {}

Result<std::unique_ptr<CompositionManager>> CompositionManager::Create() {
  auto cvd_config = CuttlefishConfig::Get();
  auto instance = cvd_config->ForDefaultInstance();
  // Aggregate all the display overlays into a single list per config
  std::vector<std::string> overlays;
  for (const auto& display : instance.display_configs()) {
    overlays.push_back(display.overlays);
  }

  std::map<int, std::vector<CompositionManager::DisplayOverlay>> domap =
      CompositionManager::ParseOverlays(overlays);
  for (auto const& [display_index, display_overlays] : domap) {
    for (auto const& display_overlay : display_overlays) {
      CF_EXPECTF(display_overlay.src_vm_index < cvd_config->Instances().size(),
                 "Invalid source overlay VM index: {}",
                 display_overlay.src_vm_index);

      const cuttlefish::CuttlefishConfig::InstanceSpecific src_instance =
          cvd_config->Instances()[display_overlay.src_vm_index];

      CF_EXPECTF(display_overlay.src_display_index <
                     src_instance.display_configs().size(),
                 "Invalid source overlay display index: {}",
                 display_overlay.src_vm_index);

      const cuttlefish::CuttlefishConfig::DisplayConfig src_display =
          src_instance.display_configs()[display_overlay.src_display_index];

      const cuttlefish::CuttlefishConfig::DisplayConfig dest_display =
          instance.display_configs()[display_index];

      CF_EXPECT(src_display.width == dest_display.width &&
                    src_display.height == dest_display.height,
                "Source and target overlay display must be of identical size.");
    }
  }

  // Calculate the instance's position within cluster
  // For display overlay config calculations
  int instance_index = instance.index();

  std::string group_uuid =
      fmt::format("{}", cvd_config->ForDefaultEnvironment().group_uuid());

  CF_EXPECT(!group_uuid.empty(), "Invalid group UUID");

  std::unique_ptr<CompositionManager> mgr(
      new CompositionManager(instance_index + 1, group_uuid, domap));

  return mgr;
}

// Whenever a display is created, a shared memory IPC ringbuffer
// is initialized so that other frames can obtain this display's contents
// for composition.
void CompositionManager::OnDisplayCreated(const DisplayCreatedEvent& e) {
  auto result = display_ring_buffer_manager_.CreateLocalDisplayBuffer(
      cluster_index_, e.display_number, e.display_width, e.display_height);

  if (!result.has_value()) {
    LOG(FATAL) << "OnDisplayCreated failed: " << result.error();
  }
}

// Called every frame.
void CompositionManager::OnFrame(uint32_t display_number, uint32_t frame_width,
                                 uint32_t frame_height,
                                 uint32_t frame_fourcc_format,
                                 uint32_t frame_stride_bytes,
                                 uint8_t* frame_pixels) {
  // First step is to push the local display pixels to the shared memory region
  // ringbuffer
  uint8_t* shmem_local_display = display_ring_buffer_manager_.WriteFrame(
      cluster_index_, display_number, frame_pixels, frame_stride_bytes,
      frame_width, frame_height);

  // Next some upkeep, the format of the frame is needed for blending
  // computations.
  LastFrameInfo last_frame_info = LastFrameInfo(
      display_number, frame_width, frame_height, frame_fourcc_format,
      frame_stride_bytes, (uint8_t*)shmem_local_display);

  last_frame_info_map_[display_number] = last_frame_info;

  // Lastly, the pixels of the current frame are modified by blending any
  // configured layers over the top of the current 'base layer'
  AlphaBlendLayers(frame_pixels, display_number, frame_width, frame_height,
                   frame_stride_bytes);
}

// This is called to 'Force a Display Composition Refresh' on a display.  It is
// triggered by a thread to force displays to constantly update so that when
// layers are updated, the user will see the blended result.
void CompositionManager::ComposeFrame(
    int display_index, std::shared_ptr<VideoFrameBuffer> buffer) {
  if (!last_frame_info_map_.count(display_index)) {
    return;
  }
  LastFrameInfo& last_frame_info = last_frame_info_map_[display_index];

  ComposeFrame(display_index, last_frame_info.frame_width_,
               last_frame_info.frame_height_, buffer);
}

uint8_t* CompositionManager::AlphaBlendLayers(uint8_t* frame_pixels,
                                              int display_number,
                                              size_t frame_width,
                                              size_t frame_height,
                                              size_t frame_stride_bytes) {
  if (cfg_overlays_.count(display_number) == 0) {
    return frame_pixels;
  }

  std::vector<DisplayOverlay>& cfg_overlays = cfg_overlays_[display_number];
  int num_overlays = cfg_overlays.size();

  std::vector<void*> overlays;
  overlays.resize(num_overlays, nullptr);

  for (int i = 0; i < num_overlays; i++) {
    if (overlays[i] != nullptr) {
      continue;
    }

    DisplayOverlay& layer = cfg_overlays[i];

    overlays[i] = display_ring_buffer_manager_.ReadFrame(
        layer.src_vm_index, layer.src_display_index, frame_width, frame_height);
  }

  for (auto i : overlays) {
    if (i) {
      alpha_blend_layer(frame_pixels, frame_height, frame_width,
                        frame_stride_bytes, static_cast<const uint8_t*>(i));
    }
  }
  return (uint8_t*)frame_pixels;
}

void CompositionManager::ComposeFrame(
    int display, size_t width, size_t height,
    std::shared_ptr<VideoFrameBuffer> buffer) {
  uint8_t* shmem_local_display = display_ring_buffer_manager_.ReadFrame(
      cluster_index_, display, width, height);

  if (frame_work_buffer_.find(display) == frame_work_buffer_.end()) {
    frame_work_buffer_[display] = std::vector<uint8_t>(width * height * 4);
  }
  const size_t tmp_stride = width * 4;
  uint8_t* tmp_buffer = frame_work_buffer_[display].data();
  memcpy(tmp_buffer, shmem_local_display, width * height * 4);

  AlphaBlendLayers(tmp_buffer, display, width, height, tmp_stride);

  libyuv::CopyPlane(tmp_buffer, static_cast<int>(tmp_stride), buffer->Data(),
                    buffer->Stride(), static_cast<int>(width * 4),
                    static_cast<int>(height));
}

}  // namespace cuttlefish
