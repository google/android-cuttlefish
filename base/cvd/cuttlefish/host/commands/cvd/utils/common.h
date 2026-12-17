/*
 * Copyright (C) 2022 The Android Open Source Project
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
#include <unordered_map>

#include "absl/strings/string_view.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

// name of environment variable to mark the launch_cvd initiated by the cvd
// server
static constexpr char kCvdMarkEnv[] = "_STARTED_BY_CVD_SERVER_";

// The name of environment variable that points to the host out directory
constexpr char kAndroidHostOut[] = "ANDROID_HOST_OUT";
// kAndroidHostOut for old branches
constexpr char kAndroidSoongHostOut[] = "ANDROID_SOONG_HOST_OUT";
constexpr char kAndroidProductOut[] = "ANDROID_PRODUCT_OUT";

std::string CvdDir();

std::string PerUserDir();

std::string PerUserCacheDir();

std::string InstanceDatabasePath();

std::string InstanceLocksPath();

Result<std::string> GroupDirFromHome(absl::string_view group_home_dir);

std::string AssemblyDirFromHome(const std::string& group_home_dir);

// Returns the path to the directory containing the host binaries, shared
// libraries and other files built with the Android build system. It searches,
// in order, the ANDROID_HOST_OUT, ANDROID_SOONG_HOST_OUT and HOME environment
// variables followed by the current directory.
Result<std::string> AndroidHostPath(
    const std::unordered_map<std::string, std::string>& env);

std::string DefaultHostPath(
    const std::unordered_map<std::string, std::string>& envs);

std::string DefaultProductPath(
    const std::unordered_map<std::string, std::string>& envs);

}  // namespace cuttlefish
