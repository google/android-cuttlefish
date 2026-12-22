/*
 * Copyright (C) 2018 The Android Open Source Project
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

#include "cuttlefish/host/libs/config/config_utils.h"

#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"

#include "cuttlefish/common/libs/utils/contains.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/random.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/managed_stdio.h"
#include "cuttlefish/process/subprocess_options.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

int InstanceFromString(std::string instance_str) {
  if (absl::StartsWith(instance_str, kVsocUserPrefix)) {
    instance_str = instance_str.substr(std::string(kVsocUserPrefix).size());
  } else if (absl::StartsWith(instance_str, kCvdNamePrefix)) {
    instance_str = instance_str.substr(std::string(kCvdNamePrefix).size());
  }

  int instance = std::stoi(instance_str);
  if (instance <= 0) {
    LOG(INFO) << "Failed to interpret \"" << instance_str << "\" as an id, "
              << "using instance id " << kDefaultInstance;
    return kDefaultInstance;
  }
  return instance;
}

int InstanceFromEnvironment() {
  std::string instance_str = StringFromEnv(kCuttlefishInstanceEnvVarName, "");
  if (instance_str.empty()) {
    // Try to get it from the user instead
    instance_str = StringFromEnv("USER", "");

    if (instance_str.empty()) {
      VLOG(0) << kCuttlefishInstanceEnvVarName
              << " and USER unset, using instance id " << kDefaultInstance;
      return kDefaultInstance;
    }
    if (!absl::StartsWith(instance_str, kVsocUserPrefix)) {
      // No user or we don't recognize this user
      VLOG(0) << "Non-vsoc user, using instance id " << kDefaultInstance;
      return kDefaultInstance;
    }
  }
  return InstanceFromString(instance_str);
}

int GetInstance() {
  static int instance_id = InstanceFromEnvironment();
  return instance_id;
}

int GetDefaultVsockCid() {
  // we assume that this function is used to configure CuttlefishConfig once
  static const int default_vsock_cid = 3 + GetInstance() - 1;
  return default_vsock_cid;
}

int GetVsockServerPort(
    const int base, const int vsock_guest_cid /**< per instance guest cid */) {
  return base + (vsock_guest_cid - 3);
}

std::string GetGlobalConfigFileLink() {
  return StringFromEnv("HOME", ".") + "/.cuttlefish_config.json";
}

std::string ForCurrentInstance(const char* prefix) {
  std::ostringstream stream;
  stream << prefix << std::setfill('0') << std::setw(2) << GetInstance();
  return stream.str();
}

std::string RandomSerialNumber(const std::string& prefix) {
  const std::string hex_characters = "0123456789ABCDEF";
  return prefix + GenerateRandomString(hex_characters, 10);
}

std::string DefaultHostArtifactsPath(const std::string& file_name) {
  return (StringFromEnv("ANDROID_HOST_OUT", StringFromEnv("HOME", ".")) + "/") +
         file_name;
}

std::string HostBinaryDir() { return DefaultHostArtifactsPath("bin"); }

namespace {

std::string SystemQemuBinaryDir() {
  for (const std::string& dir : Path()) {
    Result<std::vector<std::string>> entries = DirectoryContents(dir);
    if (!entries.has_value()) {
      continue;
    }
    for (const std::string& entry : *entries) {
      if (absl::StartsWith(entry, "qemu-system-")) {
        return dir;
      }
    }
  }
  return "/usr/bin";
}

std::optional<std::string> RunAndroidProductOut(
    const std::string& build_top,
    const std::unordered_map<std::string, std::string>* envs) {
  std::string helper = build_top + "/build/soong/bin/android_product_out";
  if (!FileExists(helper)) {
    return std::nullopt;
  }
  Command cmd(helper);
  if (envs != nullptr) {
    cmd.SetEnvironment(*envs);
  }
  Result<std::string> output =
      RunAndCaptureStdout(std::move(cmd), SubprocessOptions().Verbose(false));
  if (!output.has_value()) {
    VLOG(0) << "Failed to run " << helper << ": " << output.error();
    return std::nullopt;
  }
  std::string resolved(absl::StripAsciiWhitespace(*output));
  if (resolved.empty()) {
    return std::nullopt;
  }
  return resolved;
}

}  // namespace

bool UseQemuPrebuilt() {
#ifndef __linux__
  return false;
#else
  const std::string target_prod_str = StringFromEnv("TARGET_PRODUCT", "");
  if (!Contains(target_prod_str, "arm")) {
    return DirectoryExists(HostBinaryDir() + "/" + HostArchStr() +
                           "-linux-gnu/qemu");
  }
  return false;
#endif
}

std::string DefaultQemuBinaryDir() {
  if (UseQemuPrebuilt()) {
    return HostBinaryDir() + "/" + HostArchStr() + "-linux-gnu/qemu";
  }
  return SystemQemuBinaryDir();
}

std::string HostBinaryPath(const std::string& binary_name) {
#ifdef __ANDROID__
  return binary_name;
#else
  return HostBinaryDir() + "/" + binary_name;
#endif
}

std::string HostUsrSharePath(const std::string& file) {
  return DefaultHostArtifactsPath("usr/share/" + file);
}

std::string HostQemuBiosPath() {
  if (UseQemuPrebuilt()) {
    return DefaultHostArtifactsPath("usr/share/qemu/" + HostArchStr() +
                                    "-linux-gnu");
  }
  const std::string bin_dir = SystemQemuBinaryDir();
  if (absl::EndsWith(bin_dir, "/bin")) {
    // QEMU installs its firmware next to its binaries: <prefix>/bin and
    // <prefix>/share/qemu.
    return bin_dir.substr(0, bin_dir.size() - 4) + "/share/qemu";
  }
  return "/usr/share/qemu";
}

std::optional<std::string> ResolveAndroidProductOut(
    const std::unordered_map<std::string, std::string>& envs) {
  auto top_it = envs.find("ANDROID_BUILD_TOP");
  auto product_it = envs.find("TARGET_PRODUCT");
  if (top_it == envs.end() || top_it->second.empty() ||
      product_it == envs.end() || product_it->second.empty()) {
    return std::nullopt;
  }
  return RunAndroidProductOut(top_it->second, &envs);
}

std::string DefaultGuestImagePath(const std::string& file_name) {
  std::string product_out = StringFromEnv("ANDROID_PRODUCT_OUT", "");
  if (product_out.empty()) {
    std::string build_top = StringFromEnv("ANDROID_BUILD_TOP", "");
    std::string target_product = StringFromEnv("TARGET_PRODUCT", "");
    if (!build_top.empty() && !target_product.empty()) {
      if (std::optional<std::string> resolved =
              RunAndroidProductOut(build_top, /*envs=*/nullptr);
          resolved.has_value()) {
        product_out = std::move(*resolved);
      }
    }
  }
  if (product_out.empty()) {
    product_out = StringFromEnv("HOME", ".");
  }
  return product_out + file_name;
}

bool IsValidAndroidHostOutPath(const std::string& path) {
  std::string internal_start_bin_path = path + "/bin/cvd_internal_start";
  std::string launch_cvd_bin_path = path + "/bin/launch_cvd";
  return FileExists(internal_start_bin_path) || FileExists(launch_cvd_bin_path);
}

std::string GetSeccompPolicyDir() {
  std::string kSeccompDir =
      "usr/share/crosvm/" + HostArchStr() + "-linux-gnu/seccomp";
  return DefaultHostArtifactsPath(kSeccompDir);
}
}  // namespace cuttlefish
