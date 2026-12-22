/*
 * Copyright (C) 2017 The Android Open Source Project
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

#include "cuttlefish/host/commands/assemble_cvd/guest_config.h"

#include <fcntl.h>
#include <unistd.h>

#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "google/protobuf/io/zero_copy_stream_impl.h"
#include "google/protobuf/text_format.h"

#include "cuttlefish/common/libs/key_equals_value/key_equals_value.h"
#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/boot_image.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/kernel_path.h"
#include "cuttlefish/host/commands/assemble_cvd/flags/system_image_dir.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/libs/avb/android_version.h"
#include "cuttlefish/host/libs/config/config_utils.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/tracing/tracing.h"
#include "cuttlefish/io/native_filesystem.h"
#include "cuttlefish/pretty/optional.h"  // IWYU pragma: keep: overloads
#include "cuttlefish/pretty/pretty.h"
#include "cuttlefish/pretty/string.h"  // IWYU pragma: keep: overloads
#include "cuttlefish/pretty/struct.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

const std::unordered_map<config::GpuMode, GpuMode>& GetGpuModeMap() {
  static const auto* kGpuModeMap =
      new std::unordered_map<config::GpuMode, GpuMode>{
          {config::GpuMode::GPU_MODE_AUTO, GpuMode::Auto},
          {config::GpuMode::GPU_MODE_CUSTOM, GpuMode::Custom},
          {config::GpuMode::GPU_MODE_GFXSTREAM, GpuMode::Gfxstream},
          {config::GpuMode::GPU_MODE_GFXSTREAM_GUEST_ANGLE,
           GpuMode::GfxstreamGuestAngle},
          {config::GpuMode::GPU_MODE_GFXSTREAM_GUEST_ANGLE_HOST_LAVAPIPE,
           GpuMode::GfxstreamGuestAngleHostLavapipe},
          {config::GpuMode::GPU_MODE_GFXSTREAM_GUEST_ANGLE_HOST_SWIFTSHADER,
           GpuMode::GfxstreamGuestAngleHostSwiftshader},
          {config::GpuMode::GPU_MODE_GUEST_SWIFTSHADER,
           GpuMode::GuestSwiftshader},
          {config::GpuMode::GPU_MODE_NONE, GpuMode::None},
  };
  return *kGpuModeMap;
}

Result<OpenDiceConfig> BuildOpenDiceConfig(
    uint64_t memory_addr, uint64_t memory_size,
    std::optional<std::string> acpi_table,
    std::optional<std::string> device_tree_overlay) {
  CF_EXPECT(memory_size > 0,
            "open_dice.memory.size in guest config must be > 0");
  CF_EXPECT(acpi_table.has_value() != device_tree_overlay.has_value(),
            "open_dice in guest config must specify exactly one of "
            "acpi_table or device_tree_overlay");
  if (acpi_table.has_value()) {
    CF_EXPECT(!acpi_table->empty(),
              "open_dice.acpi_table in guest config must not be empty");
  }
  if (device_tree_overlay.has_value()) {
    CF_EXPECT(
        !device_tree_overlay->empty(),
        "open_dice.device_tree_overlay in guest config must not be empty");
  }
  return OpenDiceConfig{
      .memory_addr = memory_addr,
      .memory_size = memory_size,
      .acpi_table = std::move(acpi_table),
      .device_tree_overlay = std::move(device_tree_overlay),
  };
}

Result<void> ValidateMultiportConsoleName(absl::string_view field,
                                          absl::string_view name) {
  if (name.empty()) {
    return {};
  }
  CF_EXPECTF(std::isalnum(static_cast<unsigned char>(name.front())) &&
                 std::isalnum(static_cast<unsigned char>(name.back())),
             "multiport_consoles.{} in guest config must start and end with an "
             "alphanumeric character: '{}'",
             field, name);
  for (char c : name) {
    CF_EXPECTF(std::isalnum(static_cast<unsigned char>(c)) || c == '_' ||
                   c == '-' || c == '.',
               "multiport_consoles.{} in guest config has invalid character in "
               "'{}'",
               field, name);
  }
  return {};
}

Result<void> ValidateMultiportConsoles(
    const config::MultiportConsoles& consoles) {
  std::unordered_set<absl::string_view> names;
  auto check = [&](absl::string_view field,
                   absl::string_view name) -> Result<void> {
    if (name.empty()) {
      return {};
    }
    CF_EXPECT(ValidateMultiportConsoleName(field, name));
    CF_EXPECTF(names.insert(name).second,
               "duplicate multiport_consoles port name '{}' in guest config",
               name);
    return {};
  };
  CF_EXPECT(check("bluetooth", consoles.bluetooth()));
  CF_EXPECT(check("uwb", consoles.uwb()));
  CF_EXPECT(check("nfc", consoles.nfc()));
  return {};
}
}  // namespace

Result<void> ParseGuestConfigTextProto(const std::string& guest_config_path,
                                       GuestConfig& guest_config) {
  static const std::unordered_map<config::DeviceType, DeviceType>
      kDeviceTypeMap = {{config::DeviceType::Phone, DeviceType::Phone},
                        {config::DeviceType::Wear, DeviceType::Wear},
                        {config::DeviceType::Auto, DeviceType::Auto},
                        {config::DeviceType::Foldable, DeviceType::Foldable},
                        {config::DeviceType::Tv, DeviceType::Tv},
                        {config::DeviceType::Minidroid, DeviceType::Minidroid},
                        {config::DeviceType::Go, DeviceType::Go},
                        {config::DeviceType::Desktop, DeviceType::Desktop}};

  config::GuestConfigFile proto_config;

  const auto file_descriptor =
      open(guest_config_path.c_str(), O_RDONLY | O_CLOEXEC);
  CF_EXPECT(file_descriptor >= 0);

  google::protobuf::io::FileInputStream file_stream(file_descriptor);
  google::protobuf::TextFormat::Parser parser;
  parser.AllowUnknownField(true);
  const bool result = parser.Parse(&file_stream, &proto_config);
  CF_EXPECT(close(file_descriptor) == 0);
  CF_EXPECT(result == true);

  guest_config.device_type = DeviceType::Unknown;
  if (proto_config.has_device_type()) {
    const auto it = kDeviceTypeMap.find(proto_config.device_type());
    if (it != kDeviceTypeMap.end()) {
      guest_config.device_type = it->second;
    }
  }

  const auto& graphics_config = proto_config.graphics();
  if (graphics_config.has_gfxstream_supported()) {
    guest_config.gfxstream_supported = graphics_config.gfxstream_supported();
  }
  if (graphics_config.has_gfxstream_gl_program_binary_link_status_supported()) {
    guest_config.gfxstream_gl_program_binary_link_status_supported =
        graphics_config.gfxstream_gl_program_binary_link_status_supported();
  }
  if (graphics_config.has_cross_domain_sharable_query_ring_supported()) {
    guest_config.cross_domain_sharable_query_ring_supported =
        graphics_config.cross_domain_sharable_query_ring_supported();
  }
  if (graphics_config.has_bgra_framebuffers_supported()) {
    guest_config.supports_bgra_framebuffers =
        graphics_config.bgra_framebuffers_supported();
  }
  const auto& gpu_mode_map = GetGpuModeMap();
  for (int i = 0; i < graphics_config.gpu_mode_candidates_size(); i++) {
    config::GpuMode candidate = graphics_config.gpu_mode_candidates(i);
    const auto it = gpu_mode_map.find(candidate);
    CF_EXPECT(it != gpu_mode_map.end());
    guest_config.gpu_mode_candidates.push_back(it->second);
  }

  if (graphics_config.has_vulkan_gfxstream_apex_supported()) {
    guest_config.has_vulkan_gfxstream_apex =
        graphics_config.vulkan_gfxstream_apex_supported();
  }
  if (graphics_config.has_vulkan_lavapipe_apex_supported()) {
    guest_config.has_vulkan_lavapipe_apex =
        graphics_config.vulkan_lavapipe_apex_supported();
  }
  if (graphics_config.has_vulkan_swiftshader_apex_supported()) {
    guest_config.has_vulkan_swiftshader_apex =
        graphics_config.vulkan_swiftshader_apex_supported();
  }
  if (graphics_config.has_vulkan_venus_apex_supported()) {
    guest_config.has_vulkan_venus_apex =
        graphics_config.vulkan_venus_apex_supported();
  }
  for (const auto& display : graphics_config.displays()) {
    CF_EXPECT(display.width() > 0 && display.height() > 0,
              "Guest config display width and height must be positive");
    const int dpi = display.has_dpi() ? display.dpi() : 320;
    const int refresh_rate_hz =
        display.has_refresh_rate_hz() ? display.refresh_rate_hz() : 60;
    CF_EXPECT(dpi > 0, "Guest config display dpi must be positive");
    CF_EXPECT(refresh_rate_hz > 0,
              "Guest config display refresh_rate_hz must be positive");
    guest_config.displays.push_back(CuttlefishConfig::DisplayConfig{
        .width = display.width(),
        .height = display.height(),
        .dpi = dpi,
        .refresh_rate_hz = refresh_rate_hz,
    });
  }

  const auto& input_config = proto_config.input();
  if (input_config.has_mouse_supported()) {
    guest_config.mouse_supported = input_config.mouse_supported();
  }
  if (input_config.has_gamepad_supported()) {
    guest_config.gamepad_supported = input_config.gamepad_supported();
  }
  if (input_config.has_custom_keyboard_config()) {
    guest_config.custom_keyboard_config =
        DefaultHostArtifactsPath(input_config.custom_keyboard_config());
  }
  if (input_config.has_domkey_mapping_config()) {
    guest_config.domkey_mapping_config =
        DefaultHostArtifactsPath(input_config.domkey_mapping_config());
  }
  for (const auto& touchpad : input_config.touchpads()) {
    CF_EXPECT(touchpad.width() > 0 && touchpad.height() > 0,
              "Guest config touchpad width and height must be positive");
    CuttlefishConfig::TouchpadConfig::Type type =
        CuttlefishConfig::TouchpadConfig::Type::kTouchpad;
    switch (touchpad.type()) {
      case config::Input::TOUCHPAD_TYPE_UNSPECIFIED:
      case config::Input::TOUCHPAD_TYPE_TOUCHPAD:
        type = CuttlefishConfig::TouchpadConfig::Type::kTouchpad;
        break;
      case config::Input::TOUCHPAD_TYPE_TOUCH_NAVIGATION:
        type = CuttlefishConfig::TouchpadConfig::Type::kTouchNavigation;
        break;
      default:
        return CF_ERRF("Unknown guest config touchpad type: {}",
                       static_cast<int>(touchpad.type()));
    }
    guest_config.touchpads.push_back(CuttlefishConfig::TouchpadConfig{
        .width = touchpad.width(),
        .height = touchpad.height(),
        .type = type,
    });
  }

  if (proto_config.has_audio()) {
    guest_config.audio_settings = proto_config.audio();
  }

  const auto& network_config = proto_config.network();
  if (network_config.has_enforce_mac80211_hwsim()) {
    guest_config.enforce_mac80211_hwsim =
        network_config.enforce_mac80211_hwsim();
  }

  const auto& storage_config = proto_config.storage();
  if (storage_config.has_blank_data_image_mb()) {
    guest_config.blank_data_image_mb = storage_config.blank_data_image_mb();
  }
  if (storage_config.has_use_sdcard()) {
    guest_config.use_sdcard = storage_config.use_sdcard();
  }

  const auto& virtualization_config = proto_config.virtualization();
  if (virtualization_config.has_vhost_user_vsock()) {
    guest_config.vhost_user_vsock = virtualization_config.vhost_user_vsock();
  }
  CF_EXPECT(
      ValidateMultiportConsoles(virtualization_config.multiport_consoles()));
  guest_config.multiport_consoles = virtualization_config.multiport_consoles();
  if (virtualization_config.has_ti50_emulator_path()) {
    guest_config.ti50_emulator = virtualization_config.ti50_emulator_path();
  }
  if (virtualization_config.has_memory_mb()) {
    CF_EXPECT(virtualization_config.memory_mb() > 0,
              "Guest config memory_mb must be positive");
    guest_config.memory_mb = virtualization_config.memory_mb();
  }
  if (virtualization_config.has_open_dice()) {
    const config::OpenDice& open_dice_proto = virtualization_config.open_dice();
    CF_EXPECT(open_dice_proto.has_memory(),
              "virtualization.open_dice in guest config is missing memory");
    const config::MemoryRegion& memory = open_dice_proto.memory();
    CF_EXPECT(
        memory.has_addr(),
        "virtualization.open_dice.memory in guest config is missing addr");
    CF_EXPECT(
        memory.has_size(),
        "virtualization.open_dice.memory in guest config is missing size");

    std::optional<std::string> acpi_table;
    std::optional<std::string> device_tree_overlay;
    switch (open_dice_proto.firmware_table_case()) {
      case config::OpenDice::kAcpiTable:
        acpi_table = open_dice_proto.acpi_table();
        break;
      case config::OpenDice::kDeviceTreeOverlay:
        device_tree_overlay = open_dice_proto.device_tree_overlay();
        break;
      case config::OpenDice::FIRMWARE_TABLE_NOT_SET:
        break;
    }
    guest_config.open_dice = CF_EXPECT(
        BuildOpenDiceConfig(memory.addr(), memory.size(), std::move(acpi_table),
                            std::move(device_tree_overlay)));
  }

  // Unlike with android-info.txt, this defaults to false if not provided in the
  // proto file.
  guest_config.lights_server_enabled = proto_config.has_lights();

  const auto& services_config = proto_config.services();
  if (services_config.has_vhal_proxy_server_enabled()) {
    guest_config.vhal_proxy_server_enabled =
        services_config.vhal_proxy_server_enabled();
  }
  if (services_config.has_ambient_compute_server_binary()) {
    guest_config.ambient_compute_server_binary =
        services_config.ambient_compute_server_binary();
  }

  return {};
}

namespace {

Result<std::string> MapGetResult(
    const std::map<std::string, std::string, std::less<void>> android_info,
    absl::string_view key) {
  auto it = android_info.find(key);
  CF_EXPECT(it != android_info.end());
  return it->second;
}

bool MapHasValue(
    const std::map<std::string, std::string, std::less<void>> android_info,
    absl::string_view key, absl::string_view expected_value) {
  auto it = android_info.find(key);
  return it == android_info.end() ? false : it->second == expected_value;
}

}  // namespace

Result<void> ParseGuestConfigTxt(const std::string& guest_config_path,
                                 GuestConfig& guest_config) {
  CF_EXPECT(FileExists(guest_config_path));
  const std::string android_info_contents = ReadFile(guest_config_path);
  const std::map<std::string, std::string, std::less<void>> info =
      CF_EXPECT(ParseKeyEqualsValue(android_info_contents));

  // If that "device_type" is not explicitly set, fall back to parse "config".
  guest_config.device_type =
      ParseDeviceType(MapGetResult(info, "device_type")
                          .value_or(MapGetResult(info, "config").value_or("")));

  guest_config.gfxstream_supported =
      MapHasValue(info, "gfxstream", "supported");
  guest_config.gfxstream_gl_program_binary_link_status_supported =
      MapHasValue(info, "gfxstream_gl_program_binary_link_status", "supported");
  guest_config.cross_domain_sharable_query_ring_supported =
      MapHasValue(info, "cross_domain_sharable_query_ring", "supported");

  if (const auto res = MapGetResult(info, "gpu_mode_candidates");
      res.has_value()) {
    const std::string& gpu_mode_candidates_str = *res;
    for (const absl::string_view candidate_str :
         absl::StrSplit(gpu_mode_candidates_str, ",")) {
      const GpuMode candidate =
          CF_EXPECTF(GpuModeFromString(candidate_str),
                     "Failed to parse GPU modes from `gpu_mode_candidates`: {}",
                     gpu_mode_candidates_str);
      guest_config.gpu_mode_candidates.push_back(candidate);
    }
  }

  guest_config.has_vulkan_gfxstream_apex =
      MapHasValue(info, "vulkan_gfxstream_apex", "supported");
  guest_config.has_vulkan_lavapipe_apex =
      MapHasValue(info, "vulkan_lavapipe_apex", "supported");
  guest_config.has_vulkan_swiftshader_apex =
      MapHasValue(info, "vulkan_swiftshader_apex", "supported");
  guest_config.has_vulkan_venus_apex =
      MapHasValue(info, "vulkan_venus_apex", "supported");

  guest_config.mouse_supported = MapHasValue(info, "mouse", "supported");

  guest_config.gamepad_supported = MapHasValue(info, "gamepad", "supported");

  if (const Result<std::string> res = MapGetResult(info, "custom_keyboard");
      res.has_value()) {
    guest_config.custom_keyboard_config = DefaultHostArtifactsPath(*res);
  }

  if (const Result<std::string> res = MapGetResult(info, "domkey_mapping");
      res.has_value()) {
    guest_config.domkey_mapping_config = DefaultHostArtifactsPath(*res);
  }

  guest_config.supports_bgra_framebuffers =
      MapHasValue(info, "supports_bgra_framebuffers", "true");

  guest_config.vhost_user_vsock = MapHasValue(info, "vhost_user_vsock", "true");
  config::MultiportConsoles multiport_consoles;
  if (auto it = info.find("multiport_consoles_bluetooth"); it != info.end()) {
    multiport_consoles.set_bluetooth(it->second);
  }
  if (auto it = info.find("multiport_consoles_uwb"); it != info.end()) {
    multiport_consoles.set_uwb(it->second);
  }
  if (auto it = info.find("multiport_consoles_nfc"); it != info.end()) {
    multiport_consoles.set_nfc(it->second);
  }
  CF_EXPECT(ValidateMultiportConsoles(multiport_consoles));
  guest_config.multiport_consoles = std::move(multiport_consoles);
  guest_config.ti50_emulator = MapGetResult(info, "ti50_emulator").value_or("");
  if (auto ambient_it = info.find("ambient_compute_server_binary");
      ambient_it != info.end()) {
    guest_config.ambient_compute_server_binary = ambient_it->second;
  }

  if (const Result<std::string> res =
          MapGetResult(info, "output_audio_streams_count");
      res.has_value()) {
    CF_EXPECTF(absl::SimpleAtoi(*res, &guest_config.output_audio_streams_count),
               "Failed to parse value '{}' for output audio stream count",
               *res);
  }

  if (const Result<std::string> res =
          MapGetResult(info, "enforce_mac80211_hwsim");
      res.has_value()) {
    if (*res == "true") {
      guest_config.enforce_mac80211_hwsim = true;
    } else if (*res == "false") {
      guest_config.enforce_mac80211_hwsim = false;
    }
  }

  if (const Result<std::string> res = MapGetResult(info, "blank_data_image_mb");
      res.has_value()) {
    CF_EXPECTF(absl::SimpleAtoi(*res, &guest_config.blank_data_image_mb),
               "Failed to parse value '{}' for blank data image size", *res);
  }

  if (const Result<std::string> res =
          MapGetResult(info, "lights_server_enabled");
      res.has_value()) {
    bool value;
    if (absl::SimpleAtob(*res, &value)) {
      guest_config.lights_server_enabled = value;
    }
  }

  const Result<std::string> open_dice_addr =
      MapGetResult(info, "open_dice_memory_addr");
  const Result<std::string> open_dice_size =
      MapGetResult(info, "open_dice_memory_size");
  const Result<std::string> open_dice_acpi =
      MapGetResult(info, "open_dice_acpi_table");
  const Result<std::string> open_dice_dtbo =
      MapGetResult(info, "open_dice_device_tree_overlay");
  if (open_dice_addr.has_value() || open_dice_size.has_value() ||
      open_dice_acpi.has_value() || open_dice_dtbo.has_value()) {
    CF_EXPECT(open_dice_addr.has_value(),
              "open_dice_memory_addr must be set when configuring "
              "open_dice in android-info.txt");
    CF_EXPECT(open_dice_size.has_value(),
              "open_dice_memory_size must be set when configuring "
              "open_dice in android-info.txt");
    uint64_t memory_addr = 0;
    CF_EXPECTF(absl::SimpleHexAtoi(*open_dice_addr, &memory_addr),
               "Failed to parse value '{}' for open_dice_memory_addr",
               *open_dice_addr);
    uint64_t memory_size = 0;
    CF_EXPECTF(absl::SimpleHexAtoi(*open_dice_size, &memory_size),
               "Failed to parse value '{}' for open_dice_memory_size",
               *open_dice_size);
    std::optional<std::string> acpi_table =
        open_dice_acpi.has_value() ? std::optional<std::string>(*open_dice_acpi)
                                   : std::nullopt;
    std::optional<std::string> device_tree_overlay =
        open_dice_dtbo.has_value() ? std::optional<std::string>(*open_dice_dtbo)
                                   : std::nullopt;
    guest_config.open_dice = CF_EXPECT(
        BuildOpenDiceConfig(memory_addr, memory_size, std::move(acpi_table),
                            std::move(device_tree_overlay)));
  }

  return {};
}

PrettyStruct Pretty(const OpenDiceConfig& config, PrettyAdlPlaceholder) {
  return PrettyStruct("OpenDiceConfig")
      .Member("memory_addr", config.memory_addr)
      .Member("memory_size", config.memory_size)
      .Member("acpi_table", config.acpi_table)
      .Member("device_tree_overlay", config.device_tree_overlay);
}

PrettyStruct Pretty(const GuestConfig& config, PrettyAdlPlaceholder) {
  return PrettyStruct("GuestConfig")
      .Member("target_arch", config.target_arch)
      .Member("device_type", config.device_type)
      .Member("bootconfig_supported", config.bootconfig_supported)
      .Member("hctr2_supported", config.hctr2_supported)
      .Member("android_version_number", config.android_version_number)
      .Member("gfxstream_supported", config.gfxstream_supported)
      .Member("gfxstream_gl_program_binary_link_status_supported",
              config.gfxstream_gl_program_binary_link_status_supported)
      .Member("cross_domain_sharable_query_ring_supported",
              config.cross_domain_sharable_query_ring_supported)
      .Member("vhost_user_vsock", config.vhost_user_vsock)
      .Member("multiport_consoles", config.multiport_consoles)
      .Member("supports_bgra_framebuffers", config.supports_bgra_framebuffers)
      .Member("mouse_supported", config.mouse_supported)
      .Member("gamepad_supported", config.gamepad_supported)
      .Member("ti50_emulator", config.ti50_emulator)
      .Member("custom_keyboard_config", config.custom_keyboard_config)
      .Member("domkey_mapping_config", config.domkey_mapping_config)
      .Member("output_audio_streams_count", config.output_audio_streams_count)
      .Member("audio_settings", config.audio_settings)
      .Member("enforce_mac80211_hwsim", config.enforce_mac80211_hwsim)
      .Member("blank_data_image_mb", config.blank_data_image_mb)
      .Member("lights_server_enabled", config.lights_server_enabled)
      .Member("use_sdcard", config.use_sdcard)
      .Member("memory_mb", config.memory_mb)
      .Member("vhal_proxy_server_enabled", config.vhal_proxy_server_enabled)
      .Member("ambient_compute_server_binary",
              config.ambient_compute_server_binary)
      .Member("open_dice", config.open_dice);
}

Result<std::vector<GuestConfig>> ReadGuestConfig(
    const BootImageFlag& boot_image, const KernelPathFlag& kernel_path,
    const SystemImageDirFlag& system_image_dirs) {
  CF_TRACE("ReadGuestConfig");

  std::vector<GuestConfig> guest_configs;

  const std::string env_path = fmt::format(
      "PATH={}:{}", StringFromEnv("PATH", ""), DefaultHostArtifactsPath("bin"));
  NativeFilesystem fs;
  for (int instance_index = 0; instance_index < system_image_dirs.Size();
       instance_index++) {
    // extract-ikconfig can be called directly on the boot image since it looks
    // for the ikconfig header in the image before extracting the config list.
    // This code is liable to break if the boot image ever includes the
    // ikconfig header outside the kernel.
    std::string cur_boot_image = boot_image.ForIndex(instance_index);

    std::string kernel_image_path = "";
    if (!kernel_path.KernelPathForIndex(instance_index).empty()) {
      kernel_image_path = kernel_path.KernelPathForIndex(instance_index);
    } else if (!cur_boot_image.empty()) {
      kernel_image_path = cur_boot_image;
    }

    GuestConfig guest_config;
    guest_config.android_version_number =
        CF_EXPECT(ReadAndroidVersion(fs, cur_boot_image),
                  "Failed to read guest's android version");

    if (InSandbox()) {
      // TODO: b/359309462 - real sandboxing for extract-ikconfig
      guest_config.target_arch = HostArch();
      guest_config.bootconfig_supported = true;
      guest_config.hctr2_supported = true;
    } else {
      Command ikconfig_cmd = Command(HostBinaryPath("extract-ikconfig"))
                                 .AddParameter(kernel_image_path)
                                 .UnsetFromEnvironment("PATH")
                                 .AddEnvironmentVariable("PATH", env_path)
                                 .UnsetFromEnvironment("LC_ALL")
                                 .AddEnvironmentVariable("LC_ALL", "C");

      const std::string config =
          CF_EXPECT(RunAndCaptureStdout(std::move(ikconfig_cmd)));

      if (absl::StrContains(config, "\nCONFIG_ARM=y")) {
        guest_config.target_arch = Arch::Arm;
      } else if (absl::StrContains(config, "\nCONFIG_ARM64=y")) {
        guest_config.target_arch = Arch::Arm64;
      } else if (absl::StrContains(config, "\nCONFIG_ARCH_RV64I=y")) {
        guest_config.target_arch = Arch::RiscV64;
      } else if (absl::StrContains(config, "\nCONFIG_X86_64=y")) {
        guest_config.target_arch = Arch::X86_64;
      } else if (absl::StrContains(config, "\nCONFIG_X86=y")) {
        guest_config.target_arch = Arch::X86;
      } else {
        return CF_ERR("Unknown target architecture");
      }
      guest_config.bootconfig_supported =
          absl::StrContains(config, "\nCONFIG_BOOT_CONFIG=y");
      // Once all Cuttlefish kernel versions are at least 5.15, this code can be
      // removed. CONFIG_CRYPTO_HCTR2=y will always be set.
      // Note there's also a platform dep for hctr2 introduced in Android 14.
      // Hence the version check.
      guest_config.hctr2_supported =
          (absl::StrContains(config, "\nCONFIG_CRYPTO_HCTR2=y")) &&
          (guest_config.android_version_number != "11.0.0") &&
          (guest_config.android_version_number != "13.0.0") &&
          (guest_config.android_version_number != "11") &&
          (guest_config.android_version_number != "13");
    }

    const std::string sys_img_dir = system_image_dirs.ForIndex(instance_index);

    constexpr char kGuestConfigFilename[] = "cuttlefish-guest-config.txtpb";

    const std::string guest_config_path =
        absl::StrCat(sys_img_dir, "/", kGuestConfigFilename);
    if (FileExists(guest_config_path)) {
      CF_EXPECT(ParseGuestConfigTextProto(guest_config_path, guest_config));
    } else {
      const std::string android_info_txt_path =
          absl::StrCat(sys_img_dir, "/android-info.txt");
      CF_EXPECT(ParseGuestConfigTxt(android_info_txt_path, guest_config));
    }

    guest_configs.push_back(std::move(guest_config));
  }
  return guest_configs;
}

}  // namespace cuttlefish
