//
// Copyright (C) 2024 The Android Open Source Project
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

#include "cuttlefish/host/libs/web/cas/cas_flags.h"

#include <string>
#include <vector>

#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/flag_parser/flag.h"

namespace cuttlefish {
namespace {

std::string GetDefaultCasConfigFilePath() {
  if (FileExists(kDefaultCasConfigFilePath)) {
    return kDefaultCasConfigFilePath;
  }
  return "";
}

std::string GetDefaultDownloaderPath() {
  if (FileExists(kDefaultDownloaderPath)) {
    return kDefaultDownloaderPath;
  }
  return "";
}

}  // namespace

CasDownloaderFlags::CasDownloaderFlags()
    : cas_config_filepath(GetDefaultCasConfigFilePath()),
      downloader_path(GetDefaultDownloaderPath()),
      prefer_uncompressed(false) {}

std::vector<Flag> CasDownloaderFlags::Flags() {
  std::vector<Flag> flags;

  flags.emplace_back(cas_config_filepath.Flag("cas_config_filepath")
                         .Help("Path to the CAS downloader config file."));
  flags.emplace_back(
      downloader_path.Flag("cas_downloader_path")
          .Help("Path to the CAS downloader binary. Enables CAS downloading if "
                "specified."));
  flags.emplace_back(
      prefer_uncompressed.Flag("cas_prefer_uncompressed")
          .Help("Download uncompressed artifacts if available."));

  return flags;
}

}  // namespace cuttlefish
