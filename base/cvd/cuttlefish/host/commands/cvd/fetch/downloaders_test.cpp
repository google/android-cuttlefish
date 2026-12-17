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

#include "cuttlefish/host/commands/cvd/fetch/downloaders.h"

#include <fstream>
#include <string>

#include "android-base/file.h"
#include "fmt/base.h"
#include "fmt/format.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/cvd/fetch/build_api_flags.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {

std::string CreateTempFileWithText(const std::string& filepath,
                                   const std::string& text) {
  std::ofstream file(filepath);
  file << text;
  file.close();
  return filepath;
}

// Test fixture for common setup and teardown
class FetchCvdTests : public ::testing::Test {
 protected:
  void SetUp() override {
    // The output file for the fake cas client.
    cas_output_filepath_ = std::string(temp_dir_.path) + "/cas_output";

    // Create a fake cas client that outputs the command line when invoked.
    std::string script = fmt::format(
        R"(#!/usr/bin/env bash
# leave evidence that the script executed
rm -rf {CAS_OUTPUT_FILEPATH}
echo $@ > {CAS_OUTPUT_FILEPATH}

# handle command line flags
if [[ "$1" == "-help" ]]; then
  echo "Usage of casdownloader:" >&2
  exit 0
fi
)",
        fmt::arg("CAS_OUTPUT_FILEPATH", cas_output_filepath_));
    cas_downloader_path_ = CreateTempFileWithText(
        std::string(temp_dir_.path) + "/casdownloader", script);
    MakeFileExecutable(cas_downloader_path_);

    // Create a test CAS config that specified fake cas downloader.
    std::string text =
        fmt::format(R"({{
    "downloader-path": "{DOWNLOADER_PATH}"
}})",
                    fmt::arg("DOWNLOADER_PATH", cas_downloader_path_));
    cas_config_filepath_ = CreateTempFileWithText(
        std::string(temp_dir_.path) + "/cas_config.json", text);
  }

  TemporaryDir temp_dir_;
  std::string cas_config_filepath_;
  std::string cas_downloader_path_;
  std::string cas_output_filepath_;
  // placeholders for dependencies that do not matter for cas_downloader testing
  std::string target_directory_ = "/target_directory";
  std::string cache_base_path_ = "/cache_base_path";
};

using testing::IsFalse;
using testing::IsTrue;

TEST_F(FetchCvdTests, CasDownloaderNotCalledIfNoFlags) {
  BuildApiFlags flags = {
      .enable_caching = false,
  };

  Result<Downloaders> downloaders_res =
      Downloaders::Create(flags, target_directory_, cache_base_path_);

  EXPECT_THAT(downloaders_res, IsOk());
  EXPECT_THAT(FileExists(cas_output_filepath_), IsFalse());
}

TEST_F(FetchCvdTests, CasDownloaderInvokedIfDownloaderPathSetOnCommandLine) {
  BuildApiFlags flags = {
      .enable_caching = false,
  };
  flags.cas_downloader_flags.downloader_path.set_value(cas_downloader_path_);

  Result<Downloaders> downloaders_res =
      Downloaders::Create(flags, target_directory_, cache_base_path_);

  EXPECT_THAT(downloaders_res, IsOk());
  EXPECT_THAT(FileExists(cas_output_filepath_), IsTrue());
}

TEST_F(FetchCvdTests, CasDownloaderInvokedIfDownloaderPathSetInCasConfig) {
  BuildApiFlags flags = {
      .enable_caching = false,
  };
  flags.cas_downloader_flags.cas_config_filepath.set_value(
      cas_config_filepath_);

  Result<Downloaders> downloaders_res =
      Downloaders::Create(flags, target_directory_, cache_base_path_);

  EXPECT_THAT(downloaders_res, IsOk());
  EXPECT_THAT(FileExists(cas_output_filepath_), IsTrue());
}

}  // namespace cuttlefish
