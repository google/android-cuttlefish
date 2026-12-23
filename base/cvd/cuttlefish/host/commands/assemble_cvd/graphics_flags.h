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
#pragma once

#include <string>

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"
#include "cuttlefish/host/graphics_detector/graphics_detector.pb.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#ifndef __APPLE__
#include "cuttlefish/host/libs/config/guest_hwui_renderer.h"
#include "cuttlefish/host/libs/config/guest_renderengine_backend.h"
#include "cuttlefish/host/libs/config/guest_renderer_preload.h"
#endif
#include "cuttlefish/host/libs/config/vmm_mode.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

gfxstream::proto::GraphicsAvailability
GetGraphicsAvailabilityWithSubprocessCheck();

Result<GpuMode> SelectGpuMode(
    GpuMode requested_gpu_mode, VmmMode vmm, const GuestConfig& guest_config,
    const std::string& gpu_context_types,
    const gfxstream::proto::GraphicsAvailability& graphics_availability);

#ifndef __APPLE__

struct GraphicsSettings {
  bool enable_gpu_vhost_user = false;
  bool enable_gpu_external_blob = false;
  bool enable_gpu_system_blob = false;
  std::string angle_feature_overrides_enabled;
  std::string angle_feature_overrides_disabled;
  GuestHwuiRenderer hwui_renderer;
  GuestRenderEngineBackend renderengine_backend;
  GuestRendererPreload guest_renderer_preload;
  std::string gfxstream_transport;
  std::string gfxstream_features_string;
};

Result<GraphicsSettings> GetGraphicsSettings(
    GpuMode gpu_mode, const std::string& gpu_vhost_user_mode, VmmMode vmm_mode,
    const ::gfxstream::proto::GraphicsAvailability& graphics_availability,
    const GuestConfig& guest_config, const std::string& guest_hwui_renderer,
    const std::string& guest_renderengine_backend,
    const std::string& guest_renderer_preload,
    const std::string& gpu_renderer_features);

#endif

}  // namespace cuttlefish
