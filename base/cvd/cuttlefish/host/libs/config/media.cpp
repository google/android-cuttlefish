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

#include "cuttlefish/host/libs/config/media.h"

#include <cstddef>
#include <optional>
#include <ostream>
#include <regex>
#include <string>
#include <unordered_map>
#include <vector>

#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "android-base/parseint.h"

#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/flag_parser/gflags_compat.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr char kMediaTypeV4l2EmulatedCameraMPlane[] =
    "v4l2_emulated_camera_mplane";
constexpr char kMediaTypeV4l2EmulatedCameraMPlaneExternal[] =
    "v4l2_emulated_camera_mplane_external";
constexpr char kMediaTypeV4l2Proxy[] = "v4l2_proxy";
constexpr char kMediaTypeV4l2Stream[] = "v4l2_stream_proxy";

Flag MediaFlag() {
  return Flag::StringFlag("media").Help(
      "Colon separated media device properties: "
      "\"[type]:[key1]=[val1]:[key2]=[val2]\". "
      "Supported types:\n"
      "    'v4l2_emulated_camera_mplane': emulated media capture device "
      "(multi-plane)\n"
      "    'v4l2_emulated_camera_mplane_external': emulated media capture "
      "device (multi-plane) for the reference external camera HAL\n"
      "    'v4l2_proxy': proxy a host V4L2 device into the guest\n"
      "    'v4l2_stream_proxy': stream video from a host named pipe into the "
      "guest\n\n"
      "v4l2_proxy properties:\n"
      "    'device_path': optional, path to host V4L2 device (defaults to "
      "/dev/video0)\n\n"
      "v4l2_stream_proxy properties:\n"
      "    'input_path': path to the host named pipe\n"
      "    'input_width': width of the video stream in pixels\n"
      "    'input_height': height of the video stream in pixels\n"
      "    'input_fps': frames per second (e.g., 30 or 30000/1001)\n\n"
      "Supported keys:\n"
      "    'lens_facing': optional, supported values: 'FRONT', 'BACK', "
      "'EXTERNAL'\n\n"
      "Example usage:\n"
      "  --media=v4l2_emulated_camera_mplane:lens_facing=BACK\n"
      "  --media=v4l2_proxy:device_path=/dev/video0\n"
      "  --media=v4l2_stream_proxy:input_path=/tmp/fifo:"
      "input_width=640:input_height=480:input_fps=30\n");
}

}  // namespace

Result<std::optional<CuttlefishConfig::MediaConfig>> ParseMediaConfig(
    const std::string& flag) {
  if (flag.empty()) {
    return std::nullopt;
  }

  const std::vector<std::string> parts = absl::StrSplit(flag, ":");
  CF_EXPECTF(!parts.empty(), "Invalid media flag: \"{}\"", flag);

  const std::string& type_str = parts[0];
  CuttlefishConfig::MediaType type{CuttlefishConfig::MediaType::kUnknown};
  if (type_str == kMediaTypeV4l2EmulatedCameraMPlane) {
    type = CuttlefishConfig::MediaType::kV4l2EmulatedCameraMPlane;
  } else if (type_str == kMediaTypeV4l2EmulatedCameraMPlaneExternal) {
    type = CuttlefishConfig::MediaType::kV4l2EmulatedCameraMPlaneExternal;
  } else if (type_str == kMediaTypeV4l2Proxy) {
    type = CuttlefishConfig::MediaType::kV4l2Proxy;
  } else if (type_str == kMediaTypeV4l2Stream) {
    type = CuttlefishConfig::MediaType::kV4l2StreamProxy;
  } else {
    return CF_ERRF("Unknown media type value: \"{}\"", type_str);
  }

  std::unordered_map<std::string, std::string> props;
  for (size_t i = 1; i < parts.size(); ++i) {
    const std::vector<std::string> keyvalue = absl::StrSplit(parts[i], "=");
    CF_EXPECT_EQ(keyvalue.size(), 2,
                 "Invalid media flag key-value: \"" << parts[i] << "\" in \""
                                                    << flag << "\"");
    const std::string& prop_key = keyvalue[0];
    const std::string& prop_val = keyvalue[1];
    props[prop_key] = prop_val;
  }

  std::string lens_facing = "";
  auto lens_facing_it = props.find("lens_facing");
  if (lens_facing_it != props.end()) {
    lens_facing = lens_facing_it->second;
    CF_EXPECTF(lens_facing == "FRONT" || lens_facing == "BACK" ||
                   lens_facing == "EXTERNAL",
               "Invalid lens_facing value: {}", lens_facing);
  }

  std::optional<CuttlefishConfig::MediaConfig::V4l2ProxyConfig> v4l2_proxy;
  if (type == CuttlefishConfig::MediaType::kV4l2Proxy) {
    CuttlefishConfig::MediaConfig::V4l2ProxyConfig proxy_config = {
        .device_path = kDefaultV4l2ProxyDevicePath,
    };
    const auto device_path_it = props.find("device_path");
    if (device_path_it != props.end()) {
      static const std::regex kDevicePathRegex(R"(/dev/video[0-9]+)");
      CF_EXPECTF(std::regex_match(device_path_it->second, kDevicePathRegex),
                 "Invalid device_path: \"{}\", must be of the form /dev/videoX "
                 "where X is a number",
                 device_path_it->second);
      proxy_config.device_path = device_path_it->second;
    }
    v4l2_proxy = proxy_config;
  }

  std::optional<CuttlefishConfig::MediaConfig::V4l2StreamProxyConfig>
      v4l2_stream_proxy;
  if (type == CuttlefishConfig::MediaType::kV4l2StreamProxy) {
    CuttlefishConfig::MediaConfig::V4l2StreamProxyConfig stream_config = {};

    auto source_it = props.find("input_path");
    CF_EXPECT(source_it != props.end(),
              "Missing 'input_path' for v4l2_stream_proxy");
    stream_config.input_path = source_it->second;

    auto width_it = props.find("input_width");
    CF_EXPECT(width_it != props.end(),
              "Missing 'input_width' for v4l2_stream_proxy");
    CF_EXPECT(
        android::base::ParseInt(width_it->second, &stream_config.input_width),
        "Failed to parse input_width");
    CF_EXPECTF(stream_config.input_width > 0,
               "input_width must be positive: {}", stream_config.input_width);

    auto height_it = props.find("input_height");
    CF_EXPECT(height_it != props.end(),
              "Missing 'input_height' for v4l2_stream_proxy");
    CF_EXPECT(
        android::base::ParseInt(height_it->second, &stream_config.input_height),
        "Failed to parse input_height");
    CF_EXPECTF(stream_config.input_height > 0,
               "input_height must be positive: {}", stream_config.input_height);

    auto fps_it = props.find("input_fps");
    CF_EXPECT(fps_it != props.end(),
              "Missing 'input_fps' for v4l2_stream_proxy");
    stream_config.input_fps = fps_it->second;

    v4l2_stream_proxy = stream_config;
  }

  return CuttlefishConfig::MediaConfig{
      .type = type,
      .lens_facing = lens_facing,
      .v4l2_proxy = v4l2_proxy,
      .v4l2_stream_proxy = v4l2_stream_proxy,
  };
}

Result<std::vector<std::vector<CuttlefishConfig::MediaConfig>>>
ParseMediaConfigsFromArgs(std::vector<std::string>& args, int num_instances) {
  std::vector<std::string> repeated_media_flag_values;
  const std::vector<Flag> media_flags = {
      MediaFlag().Setter([&](absl::string_view arg) -> Result<void> {
        repeated_media_flag_values.emplace_back(arg);
        return {};
      }),
  };
  CF_EXPECT(ConsumeFlags(media_flags, args), "Failed to parse media flags.");

  CF_EXPECT_GT(num_instances, 0,
               "num_instances must be positive: " << num_instances);

  std::vector<std::vector<CuttlefishConfig::MediaConfig>> configs(
      num_instances);
  for (const std::string& flag_val : repeated_media_flag_values) {
    const std::vector<absl::string_view> per_instance =
        absl::StrSplit(flag_val, ',');
    CF_EXPECTF(per_instance.size() == static_cast<size_t>(num_instances),
               "Invalid media flag, number of comma separated values ({}) does "
               "not match the number of instances ({}) for --media=\"{}\"",
               per_instance.size(), num_instances, flag_val);

    for (int i = 0; i < num_instances; ++i) {
      const std::string media_str(per_instance[i]);
      if (!media_str.empty()) {
        const std::optional<CuttlefishConfig::MediaConfig> config =
            CF_EXPECT(ParseMediaConfig(media_str));
        if (config.has_value()) {
          configs[i].push_back(*config);
        }
      }
    }
  }
  return configs;
}

void WriteMediaFlagsHelpXml(std::ostream& out) {
  WriteGflagsCompatXml(MediaFlag(), out);
}

}  // namespace cuttlefish
