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

#include "cuttlefish/host/libs/web/cas/cas_downloader.h"

#include <stddef.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/strings/str_split.h"
#include "android-base/file.h"
#include "fmt/base.h"
#include "fmt/core.h"
#include "fmt/format.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/device_build_string.h"
#include "cuttlefish/host/libs/web/cas/cas_digests_fetcher.h"
#include "cuttlefish/host/libs/web/cas/cas_flags.h"
#include "cuttlefish/posix/remove.h"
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

namespace {

Result<void> RemoveFileIfExists(const std::string& path) {
  if (FileExists(path)) {
    CF_EXPECT(RemoveFile(path));
  }
  return {};
}

// The digest of `artifact_name` in `build`, which the fake CAS downloader from
// `FakeDownloaderForDigests` downloads into a file named `artifact_name`.
std::string DigestOf(const DeviceBuild& build,
                     const std::string& artifact_name) {
  return fmt::format("{}@{}:{}", artifact_name, build.id, build.target);
}

CasDigests MakeCasDigests(std::map<std::string, std::string> digests) {
  return CasDigests{
      .cas_instance = "cas_instance",
      .cas_addr = "cas_addr",
      .digests = std::move(digests),
  };
}

// Lightweight fake `CasDigestsFetcher` for testing `CasDownloader` without a
// `BuildApi` or JSON parsing. Thread-safe when `get_digests` is.
class FakeCasDigestsFetcher : public CasDigestsFetcher {
 public:
  Result<const CasDigests*> GetDigests(const DeviceBuild& build) override {
    {
      std::lock_guard<std::mutex> lock(mutex);
      requested_builds.push_back(build.id + ":" + build.target);
    }
    if (get_digests != nullptr) {
      return CF_EXPECT(get_digests(build));
    }
    if (error.has_value()) {
      return CF_ERR(*error);
    }
    CF_EXPECT(digests.has_value(), "No digests set up");
    return &*digests;
  }

  std::function<Result<const CasDigests*>(const DeviceBuild&)> get_digests;
  std::optional<CasDigests> digests;
  std::optional<std::string> error;
  std::mutex mutex;
  // As "build_id:build_target".
  std::vector<std::string> requested_builds;
};

std::vector<std::string> Lines(const std::string& text) {
  return absl::StrSplit(text, '\n', absl::SkipEmpty());
}

// The arguments in a line of output of `FakeDownloaderForDigests`.
std::vector<std::string> Args(const std::string& line) {
  return absl::StrSplit(line, ' ', absl::SkipEmpty());
}

}  // namespace

class CasDownloaderTests : public ::testing::Test {
 protected:
  std::string FakeCasdownloader(const std::string& text) {
    std::string fake_casdownloader_filepath = CreateTempFileWithText(
        std::string(temp_dir_.path) + "/casdownloader", text);
    MakeFileExecutable(fake_casdownloader_filepath);
    return fake_casdownloader_filepath;
  }

  template <typename... Args>
  std::string CreateCasConfig(const std::string& downloader_path,
                              bool prefer_uncompressed, Args... flag_args) {
    std::string flags_string = "";
    std::vector<std::string> flags = {flag_args...};
    bool first_flag = true;
    for (const std::string& flag : flags) {
      if (first_flag) {
        first_flag = false;
      } else {
        flags_string += ",";
      }
      size_t pos = flag.find('=');
      if (pos != std::string::npos) {
        std::string name = flag.substr(0, pos);
        std::string value = flag.substr(pos + 1);
        if (value == "false") {
          flags_string += fmt::format("\n      \"{}\": false", name);
        } else {
          // Emit pure-digit values as JSON numbers so jsoncpp asInt64() works.
          bool is_number = !value.empty() &&
                           std::all_of(value.begin(), value.end(), ::isdigit);
          if (is_number) {
            flags_string += fmt::format("\n      \"{}\": {}", name, value);
          } else {
            flags_string += fmt::format("\n      \"{}\": \"{}\"", name, value);
          }
        }
      } else {
        flags_string += fmt::format("\n      \"{}\": true", flag);
      }
    }
    std::string prefer_uncompressed_string = "";
    if (prefer_uncompressed) {
      prefer_uncompressed_string = R"("prefer-uncompressed": true,)";
    }
    std::string text =
        fmt::format(R"({{
    "downloader-path": "{DOWNLOADER_PATH}",
    {PREFER_UNCOMPRESSED}
    "flags": {{
      {FLAGS}
    }}
}})",
                    fmt::arg("DOWNLOADER_PATH", downloader_path),
                    fmt::arg("PREFER_UNCOMPRESSED", prefer_uncompressed_string),
                    fmt::arg("FLAGS", flags_string));
    return CreateTempFileWithText(
        std::string(temp_dir_.path) + "/cas_config.json", text);
  }

  std::unique_ptr<CasDownloader> CasFromCommandLine(
      std::string service_account_filepath, CasDownloaderFlags flags) {
    Result<std::unique_ptr<CasDownloader>> result = CasDownloader::Create(
        flags, service_account_filepath, digests_fetcher_);
    if (result.has_value()) {
      return std::move(result.value());
    }
    return nullptr;
  }

  template <typename... Args>
  std::unique_ptr<CasDownloader> CasWithServiceAccountUsingConfig(
      std::string service_account_filepath, bool prefer_uncompressed = false,
      Args... flag_args) {
    std::string cas_config_filepath =
        CreateCasConfig(downloader_path_, prefer_uncompressed, flag_args...);
    CasDownloaderFlags flags;
    flags.cas_config_filepath.set_value(cas_config_filepath);
    Result<std::unique_ptr<CasDownloader>> result = CasDownloader::Create(
        flags, service_account_filepath, digests_fetcher_);
    if (result.has_value()) {
      return std::move(result.value());
    }
    return nullptr;
  }

  template <typename... Args>
  std::unique_ptr<CasDownloader> CasUsingConfig(Args... flag_args) {
    return CasWithServiceAccountUsingConfig("", false, flag_args...);
  }

  template <typename... Args>
  std::unique_ptr<CasDownloader> CasPreferUncompressedUsingConfig(
      Args... flag_args) {
    return CasWithServiceAccountUsingConfig("", true, flag_args...);
  }

  template <typename... Args>
  std::string FakeDownloaderForArtifactAndFlags(std::string artifact_path,
                                                Args... flag_args) {
    std::vector<std::string> flags = {flag_args...};
    std::string flags_string = "";
    for (const std::string& flag : flags) {
      flags_string += fmt::format("echo \"  -{}=...\" >&2\n  ", flag);
    }
    std::string create_artifact_string = "touch " + artifact_path;
    std::string script =
        fmt::format(R"(#!/usr/bin/env bash
if [[ "$1" == "-help" ]]; then
  echo "Usage of casdownloader:" >&2
  {FLAGS}
else
  {CREATE_ARTIFACT}
  rm -rf {CAS_OUTPUT_FILEPATH}
  echo $@ > {CAS_OUTPUT_FILEPATH}
fi
)",
                    fmt::arg("FLAGS", flags_string),
                    fmt::arg("CREATE_ARTIFACT", create_artifact_string),
                    fmt::arg("CAS_OUTPUT_FILEPATH", cas_output_filepath_));
    return FakeCasdownloader(script);
  }

  // A fake CAS downloader that supports `flag_args`, downloads each digest from
  // `DigestOf` into a file named after the artifact, and appends its arguments
  // as a line to `cas_output_filepath_`, so that concurrent downloads can be
  // told apart.
  template <typename... Args>
  std::string FakeDownloaderForDigests(Args... flag_args) {
    std::vector<std::string> flags = {flag_args...};
    std::string flags_string = "";
    for (const std::string& flag : flags) {
      flags_string += fmt::format("echo \"  -{}=...\" >&2\n  ", flag);
    }
    std::string script =
        fmt::format(R"(#!/usr/bin/env bash
if [[ "$1" == "-help" ]]; then
  echo "Usage of casdownloader:" >&2
  {FLAGS}
else
  for arg in "$@"; do
    case "$arg" in
      -dir=*) dir="${{arg#-dir=}}" ;;
      -digest=*) digest="${{arg#-digest=}}" ;;
    esac
  done
  touch "$dir/${{digest%%@*}}"
  echo "$@" >> {CAS_OUTPUT_FILEPATH}
fi
)",
                    fmt::arg("FLAGS", flags_string),
                    fmt::arg("CAS_OUTPUT_FILEPATH", cas_output_filepath_));
    return FakeCasdownloader(script);
  }

  DeviceBuild MakeDeviceBuild(const std::string& id, const std::string& target,
                              const std::string& branch = "") {
    DeviceBuild b;
    b.id = id;
    b.target = target;

    if (!branch.empty()) {
      b.branch = branch;
    }

    return b;
  }

  Result<std::string> DownloadWithDigests(
      CasDownloader& cas, const DeviceBuild& build,
      const std::string& artifact_name,
      std::map<std::string, std::string> digests,
      const std::optional<std::string>& stats_filepath = std::nullopt) {
    digests_fetcher_.digests = MakeCasDigests(std::move(digests));
    if (stats_filepath.has_value()) {
      return CF_EXPECT(
          cas.DownloadFile(build, target_dir_, artifact_name, stats_filepath));
    }
    return CF_EXPECT(cas.DownloadFile(build, target_dir_, artifact_name));
  }

  Result<void> CreateTestDirs() {
    target_dir_ = std::string(temp_dir_.path) + "/target_dir";
    CF_EXPECT(EnsureDirectoryExists(target_dir_, 0755));
    cas_output_filepath_ = std::string(temp_dir_.path) + "/cas_output";
    return {};
  }

  void SetUp() override {
    Result<void> result = CreateTestDirs();
    if (!result.has_value()) {
      FAIL() << result.error();
    }
  }

  TemporaryDir temp_dir_;
  FakeCasDigestsFetcher digests_fetcher_;
  std::string target_dir_;
  std::string cas_output_filepath_;
  std::string cas_config_filepath_;
  std::string downloader_path_;
  std::string service_account_filepath_;
};

using testing::AllOf;
using testing::Contains;
using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::IsFalse;
using testing::Not;
using testing::NotNull;
using testing::SizeIs;

TEST_F(CasDownloaderTests, FailsToCreateWithInvalidConfigPath) {
  CasDownloaderFlags flags;
  flags.cas_config_filepath.set_value("invalid_config_path");
  Result<std::unique_ptr<CasDownloader>> result =
      CasDownloader::Create(flags, "", digests_fetcher_);

  EXPECT_THAT(result, IsError());
}

TEST_F(CasDownloaderTests, FailsToCreateWithInvalidCasDownloaderPath) {
  downloader_path_ = "invalid_downloader_path";
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();

  EXPECT_THAT(cas, Eq(nullptr));
}

TEST_F(CasDownloaderTests, UsesAdcIfServiceAccountUnavailable) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-use-adc"));
  EXPECT_THAT(output, Not(HasSubstr("-service-account-json")));
}

TEST_F(CasDownloaderTests, UsesServiceAccountIfAvailable) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  service_account_filepath_ = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/service_account.json", "service_account");
  std::unique_ptr<CasDownloader> cas =
      CasWithServiceAccountUsingConfig(service_account_filepath_, false);

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, Not(HasSubstr("-use-adc")));
  EXPECT_THAT(output, HasSubstr("-service-account-json"));
}

TEST_F(CasDownloaderTests, UsesServiceAccountFromConfig) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  const std::string config_service_account_filepath = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/config_sa.json", "service_account");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("service-account-json=" + config_service_account_filepath);
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, Not(HasSubstr("-use-adc")));
  EXPECT_THAT(output, HasSubstr("-service-account-json=" +
                                config_service_account_filepath));
}

TEST_F(CasDownloaderTests, ConfigServiceAccountOverridesCommandLine) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  const std::string config_service_account_filepath = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/config_sa.json", "service_account");
  service_account_filepath_ = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/cli_sa.json", "service_account");
  std::unique_ptr<CasDownloader> cas = CasWithServiceAccountUsingConfig(
      service_account_filepath_, false,
      "service-account-json=" + config_service_account_filepath);
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, Not(HasSubstr("-use-adc")));
  EXPECT_THAT(output, HasSubstr("-service-account-json=" +
                                config_service_account_filepath));
  EXPECT_THAT(output, Not(HasSubstr(service_account_filepath_)));
}

TEST_F(CasDownloaderTests, FailsToCreateWithMissingConfigServiceAccount) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("service-account-json=" + std::string(temp_dir_.path) +
                     "/does_not_exist.json");

  EXPECT_THAT(cas, Eq(nullptr));
}

TEST_F(CasDownloaderTests, FailsToCreateWithNonStringConfigServiceAccount) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::string config_path = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/bad_sa_config.json",
      fmt::format(R"({{
    "downloader-path": "{DOWNLOADER_PATH}",
    "flags": {{
      "service-account-json": ["key.json"]
    }}
}})",
                  fmt::arg("DOWNLOADER_PATH", downloader_path_)));
  CasDownloaderFlags flags;
  flags.cas_config_filepath.set_value(config_path);

  Result<std::unique_ptr<CasDownloader>> result =
      CasDownloader::Create(flags, "", digests_fetcher_);

  EXPECT_THAT(result, IsError());
}

TEST_F(CasDownloaderTests, FailsToCreateWithMalformedConfigTypes) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  const std::vector<std::string> bad_configs = {
      R"(["not-an-object"])",
      fmt::format(R"({{"downloader-path": ["{}"], "flags": {{}}}})",
                  downloader_path_),
      fmt::format(
          R"({{"downloader-path": "{}", "prefer-uncompressed": "true"}})",
          downloader_path_),
      fmt::format(R"({{"downloader-path": "{}", "flags": ["not-an-object"]}})",
                  downloader_path_),
  };
  for (size_t i = 0; i < bad_configs.size(); ++i) {
    std::string config_path = CreateTempFileWithText(
        fmt::format("{}/malformed_config_{}.json", temp_dir_.path, i),
        bad_configs[i]);
    CasDownloaderFlags flags;
    flags.cas_config_filepath.set_value(config_path);

    Result<std::unique_ptr<CasDownloader>> result =
        CasDownloader::Create(flags, "", digests_fetcher_);

    EXPECT_THAT(result, IsError()) << "config[" << i << "]: " << bad_configs[i];
  }
}

TEST_F(CasDownloaderTests,
       IgnoresNonScalarFlagsAndDisablesCacheWhenCacheDirNotString) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "cache-dir", "rpc-timeout",
      "cas-concurrency", "memory-limit", "get-tree-timeout");
  std::string config_path = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/non_scalar_flags_config.json",
      fmt::format(R"({{
    "downloader-path": "{DOWNLOADER_PATH}",
    "flags": {{
      "cache-dir": {{"path": "/tmp/cache"}},
      "rpc-timeout": ["120s"],
      "cas-concurrency": {{"value": 100}},
      "memory-limit": null,
      "get-tree-timeout": "60s"
    }}
}})",
                  fmt::arg("DOWNLOADER_PATH", downloader_path_)));
  CasDownloaderFlags flags;
  flags.cas_config_filepath.set_value(config_path);
  Result<std::unique_ptr<CasDownloader>> cas =
      CasDownloader::Create(flags, "", digests_fetcher_);
  ASSERT_THAT(cas, IsOk());

  Result<std::string> download = DownloadWithDigests(
      **cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-disable-cache"));
  EXPECT_THAT(output, HasSubstr("-get-tree-timeout=60s"));
  EXPECT_THAT(output, Not(HasSubstr("-cache-dir")));
  EXPECT_THAT(output, Not(HasSubstr("-rpc-timeout")));
  EXPECT_THAT(output, Not(HasSubstr("-cas-concurrency")));
  EXPECT_THAT(output, Not(HasSubstr("-memory-limit")));
}

TEST_F(CasDownloaderTests, IgnoresUnsupportedFlags) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig("unsupported-flag=value");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, Not(HasSubstr("-unsupported-flag")));
}

TEST_F(CasDownloaderTests, HandlesBoolFlagsGenerically) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "use-hardlink", "enable-streamz");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("use-hardlink=false", "enable-streamz");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-use-hardlink=false"));
  EXPECT_THAT(output, HasSubstr("-enable-streamz=true"));
}

TEST_F(CasDownloaderTests, HandlesInvocationIdFlag) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "invocation-id");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("invocation-id=caller=caller");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target", "branch"),
      "artifact-img-name", {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-invocation-id=caller=caller,bid=build_id,"
                                "branch=branch,flavor=build_target"));
}

TEST_F(CasDownloaderTests, HandlesUnexpectedHelpOutput) {
  std::string script = fmt::format(
      R"(#!/usr/bin/env bash
if [[ "$1" == "-help" ]]; then
  echo "Usage of casdownloader:" >&2
  echo "  -use-hardlink" >&2  # missing the ending "=...", should never occur.
else
  touch {TARGET_DIR}/artifact-img-name
  rm -rf {CAS_CLIENT_OUTPUT_FILEPATH}
  echo $@ > {CAS_CLIENT_OUTPUT_FILEPATH}
fi
)",
      fmt::arg("TARGET_DIR", target_dir_),
      fmt::arg("CAS_CLIENT_OUTPUT_FILEPATH", cas_output_filepath_));
  downloader_path_ = FakeCasdownloader(script);
  std::unique_ptr<CasDownloader> cas = CasUsingConfig("use-hardlink=false");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-use-hardlink=false"));
}

TEST_F(CasDownloaderTests, PassesOptionalStatsFilepathWhenSet) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "dump-json");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  std::string stats_filepath = target_dir_ + "/stats.json";

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}}, stats_filepath);

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-dump-json=" + stats_filepath));
}

TEST_F(CasDownloaderTests, RecognizesValidFlags) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "rpc-timeout");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig("rpc-timeout=120s");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-cas-instance=cas_instance"));
  EXPECT_THAT(output, HasSubstr("-cas-addr=cas_addr"));
  EXPECT_THAT(output, HasSubstr("-digest=digest"));
  EXPECT_THAT(output, HasSubstr("-dir=" + target_dir_));
  EXPECT_THAT(output, HasSubstr("-rpc-timeout=120s"));
}

TEST_F(CasDownloaderTests, DisablesCacheIfCacheDirNotSet) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-disable-cache"));
  EXPECT_THAT(output, Not(HasSubstr("-cache-dir=")));
}

TEST_F(CasDownloaderTests, CacheEnabledIfCacheDirSet) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "cache-dir");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("cache-dir=path/to/cache");

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, Not(HasSubstr("-disable-cache")));
  EXPECT_THAT(output, HasSubstr("-cache-dir=path/to/cache"));
}

TEST_F(CasDownloaderTests, FailsIfDigestsFetcherFails) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  digests_fetcher_.error = "Failed to fetch digests";

  Result<std::string> download = cas->DownloadFile(
      MakeDeviceBuild("id_1", "target_1"), target_dir_, "artifact-img-3");

  EXPECT_THAT(download,
              IsErrorAndMessage(HasSubstr("Failed to fetch digests")));
  EXPECT_THAT(FileExists(cas_output_filepath_), IsFalse());
  EXPECT_THAT(digests_fetcher_.requested_builds, ElementsAre("id_1:target_1"));
}

TEST_F(CasDownloaderTests, FailsIfArtifactNotInDigests) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("id_1", "target_1"), "artifact-img-3",
      {
          {"_chunked_artifact-img-1", "digest_1"},
          {"_chunked_artifact-img-2", "digest_2"},
      });

  EXPECT_THAT(download, IsError());
  EXPECT_THAT(FileExists(cas_output_filepath_), IsFalse());
  EXPECT_THAT(digests_fetcher_.requested_builds, ElementsAre("id_1:target_1"));
}

TEST_F(CasDownloaderTests, DownloadsUncompressedIfPreferUncompressed) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-zip");
  std::unique_ptr<CasDownloader> cas = CasPreferUncompressedUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("id_1", "target_1"), "artifact-img-zip",
      {
          {"_chunked_artifact-img-zip", "digest_compressed"},
          {"_chunked_dir_artifact-img-zip", "digest_uncompressed"},
      });

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("digest=digest_uncompressed"));
}

TEST_F(CasDownloaderTests, DownloadsCompressedIfNotPreferUncompressed) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-zip");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("id_1", "target_1"), "artifact-img-zip",
      {
          {"_chunked_artifact-img-zip", "digest_compressed"},
          {"_chunked_dir_artifact-img-zip", "digest_uncompressed"},
      });

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("digest=digest_compressed"));
}

TEST_F(CasDownloaderTests,
       DownloadsCompressedIfPreferUncompressedButUnavailable) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-zip");
  std::unique_ptr<CasDownloader> cas = CasPreferUncompressedUsingConfig();

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("id_1", "target_1"), "artifact-img-zip",
      {{"_chunked_artifact-img-zip", "digest_compressed"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("digest=digest_compressed"));
}

TEST_F(CasDownloaderTests, CreatesWithoutConfigFileUsingCliFlags) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-zip", "cas-concurrency", "rpc-timeout",
      "get-tree-timeout");
  CasDownloaderFlags flags;
  flags.cas_config_filepath.set_value("");
  flags.downloader_path.set_value(downloader_path_);
  flags.prefer_uncompressed.set_value(true);
  std::unique_ptr<CasDownloader> cas = CasFromCommandLine("", flags);
  ASSERT_THAT(cas, NotNull());

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-zip",
      {
          {"_chunked_artifact-img-zip", "digest_compressed"},
          {"_chunked_dir_artifact-img-zip", "digest_uncompressed"},
      });

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-digest=digest_uncompressed"));
  EXPECT_THAT(output, HasSubstr("-disable-cache"));
  // casdownloader owns its own RPC/concurrency defaults when no config sets
  // them.
  EXPECT_THAT(output, Not(HasSubstr("-cas-concurrency=")));
  EXPECT_THAT(output, Not(HasSubstr("-rpc-timeout=")));
  EXPECT_THAT(output, Not(HasSubstr("-get-tree-timeout=")));
}

TEST_F(CasDownloaderTests, CliFlagsOverrideConfigValues) {
  std::string config_downloader = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/wrong-artifact-img", "rpc-timeout");
  std::string cli_downloader = CreateTempFileWithText(
      std::string(temp_dir_.path) + "/cli_casdownloader",
      fmt::format(R"(#!/usr/bin/env bash
if [[ "$1" == "-help" ]]; then
  echo "Usage of casdownloader:" >&2
  echo "  -rpc-timeout=..." >&2
else
  touch {ARTIFACT}
  rm -rf {OUT}
  echo $@ > {OUT}
fi
)",
                  fmt::arg("ARTIFACT", target_dir_ + "/artifact-img-zip"),
                  fmt::arg("OUT", cas_output_filepath_)));
  MakeFileExecutable(cli_downloader);
  std::string config_path = CreateCasConfig(
      config_downloader, /*prefer_uncompressed=*/false, "rpc-timeout=90s");

  CasDownloaderFlags flags;
  flags.cas_config_filepath.set_value(config_path);
  flags.downloader_path.set_value(cli_downloader);
  flags.prefer_uncompressed.set_value(true);
  std::unique_ptr<CasDownloader> cas = CasFromCommandLine("", flags);
  ASSERT_THAT(cas, NotNull());

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-zip",
      {
          {"_chunked_artifact-img-zip", "digest_compressed"},
          {"_chunked_dir_artifact-img-zip", "digest_uncompressed"},
      });

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-digest=digest_uncompressed"));
  EXPECT_THAT(output, HasSubstr("-rpc-timeout=90s"));
}

TEST_F(CasDownloaderTests, DoesNotInjectDefaultRpcOrCacheMaxSizeFlags) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "cache-dir", "cache-max-size",
      "memory-limit", "cas-concurrency", "rpc-timeout",
      "get-capabilities-timeout", "get-tree-timeout",
      "batch-read-blobs-timeout", "batch-update-blobs-timeout");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("cache-dir=path/to/cache");
  ASSERT_THAT(cas, NotNull());

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-cache-dir=path/to/cache"));
  EXPECT_THAT(output, Not(HasSubstr("-cache-max-size=")));
  EXPECT_THAT(output, Not(HasSubstr("-memory-limit=")));
  EXPECT_THAT(output, Not(HasSubstr("-cas-concurrency=")));
  EXPECT_THAT(output, Not(HasSubstr("-rpc-timeout=")));
  EXPECT_THAT(output, Not(HasSubstr("-get-capabilities-timeout=")));
  EXPECT_THAT(output, Not(HasSubstr("-get-tree-timeout=")));
  EXPECT_THAT(output, Not(HasSubstr("-batch-read-blobs-timeout=")));
  EXPECT_THAT(output, Not(HasSubstr("-batch-update-blobs-timeout=")));
}

TEST_F(CasDownloaderTests, PassesConfigCacheMaxSizeUnmodified) {
  downloader_path_ = FakeDownloaderForArtifactAndFlags(
      target_dir_ + "/artifact-img-name", "cache-dir", "cache-max-size");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("cache-dir=path/to/cache", "cache-max-size=0");
  ASSERT_THAT(cas, NotNull());

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-cache-max-size=0"));
}

TEST_F(CasDownloaderTests, DownloadFileReturnsTheArtifactPath) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOkAndValue(target_dir_ + "/artifact-img-name"));
}

TEST_F(CasDownloaderTests, RequestsDigestsForTheBuild) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "artifact-img-name",
      {{"_chunked_artifact-img-name", "digest"}});

  EXPECT_THAT(download, IsOk());
  EXPECT_THAT(digests_fetcher_.requested_builds,
              ElementsAre("build_id:build_target"));
}

TEST_F(CasDownloaderTests, DownloadsUncompressedIntoTheArtifactPath) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-zip");
  std::unique_ptr<CasDownloader> cas = CasPreferUncompressedUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("id_1", "target_1"), "artifact-img-zip",
      {{"_chunked_dir_artifact-img-zip", "digest_uncompressed"}});

  EXPECT_THAT(download, IsOkAndValue(target_dir_ + "/artifact-img-zip"));
  std::string output = ReadFile(cas_output_filepath_);
  EXPECT_THAT(output, HasSubstr("-dir=" + target_dir_ + "/artifact-img-zip "));
}

TEST_F(CasDownloaderTests, RejectsArtifactsWithoutImgBeforeAnyWork) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/misc_info.txt");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));
  EXPECT_THAT(RemoveFileIfExists(cas_output_filepath_), IsOk());

  Result<std::string> download = DownloadWithDigests(
      *cas, MakeDeviceBuild("build_id", "build_target"), "misc_info.txt",
      {{"_chunked_misc_info.txt", "digest"}});

  EXPECT_THAT(download, IsErrorAndMessage(HasSubstr("misc_info.txt")));
  EXPECT_THAT(digests_fetcher_.requested_builds, IsEmpty());
  EXPECT_THAT(FileExists(cas_output_filepath_), IsFalse());
}

TEST_F(CasDownloaderTests, GetBuildIsNotSupported) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  EXPECT_THAT(cas->GetBuild(DeviceBuildString{.branch_or_id = "build_id",
                                              .target = "build_target"}),
              IsError());
}

TEST_F(CasDownloaderTests, FileReaderIsNotSupported) {
  downloader_path_ =
      FakeDownloaderForArtifactAndFlags(target_dir_ + "/artifact-img-name");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));

  EXPECT_THAT(cas->FileReader(MakeDeviceBuild("build_id", "build_target"),
                              "artifact-img-name"),
              IsError());
  EXPECT_THAT(digests_fetcher_.requested_builds, IsEmpty());
}

TEST_F(CasDownloaderTests, InvocationIdHasTheBuildInfoOfEachDownload) {
  downloader_path_ = FakeDownloaderForDigests("invocation-id");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("invocation-id=caller=caller");
  ASSERT_THAT(cas, Not(Eq(nullptr)));
  const DeviceBuild build_1 = MakeDeviceBuild("id_1", "target_1", "branch_1");
  const DeviceBuild build_2 = MakeDeviceBuild("id_2", "target_2", "branch_2");
  const CasDigests digests_1 = MakeCasDigests(
      {{"_chunked_artifact-img-1", DigestOf(build_1, "artifact-img-1")}});
  const CasDigests digests_2 = MakeCasDigests(
      {{"_chunked_artifact-img-1", DigestOf(build_2, "artifact-img-1")}});
  digests_fetcher_.get_digests =
      [&](const DeviceBuild& build) -> Result<const CasDigests*> {
    return build.id == "id_1" ? &digests_1 : &digests_2;
  };

  EXPECT_THAT(cas->DownloadFile(build_1, target_dir_, "artifact-img-1"),
              IsOk());
  EXPECT_THAT(cas->DownloadFile(build_2, target_dir_, "artifact-img-1"),
              IsOk());
  EXPECT_THAT(cas->DownloadFile(build_1, target_dir_, "artifact-img-1"),
              IsOk());

  std::vector<std::string> lines = Lines(ReadFile(cas_output_filepath_));
  ASSERT_THAT(lines, SizeIs(3));
  const std::string build_1_invocation_id =
      "-invocation-id=caller=caller,bid=id_1,branch=branch_1,flavor=target_1";
  const std::string build_2_invocation_id =
      "-invocation-id=caller=caller,bid=id_2,branch=branch_2,flavor=target_2";
  EXPECT_THAT(Args(lines[0]), Contains(build_1_invocation_id));
  EXPECT_THAT(Args(lines[1]), Contains(build_2_invocation_id));
  EXPECT_THAT(Args(lines[2]), Contains(build_1_invocation_id));
}

TEST_F(CasDownloaderTests, ConcurrentDownloadsHaveTheirOwnInvocationIds) {
  downloader_path_ = FakeDownloaderForDigests("invocation-id");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("invocation-id=caller=caller");
  ASSERT_THAT(cas, Not(Eq(nullptr)));
  constexpr int kNumBuilds = 8;
  std::vector<DeviceBuild> builds;
  std::map<std::string, CasDigests> digests_by_build;
  for (int i = 0; i < kNumBuilds; i++) {
    DeviceBuild build =
        MakeDeviceBuild(fmt::format("id_{}", i), fmt::format("target_{}", i),
                        fmt::format("branch_{}", i));
    std::string artifact = "artifact-img-" + build.id;
    digests_by_build[build.id] =
        MakeCasDigests({{"_chunked_" + artifact, DigestOf(build, artifact)}});
    builds.push_back(std::move(build));
  }
  digests_fetcher_.get_digests = [&digests_by_build](const DeviceBuild& build)
      -> Result<const CasDigests*> { return &digests_by_build.at(build.id); };

  std::vector<Result<std::string>> downloads(kNumBuilds);
  std::vector<std::thread> threads;
  for (int i = 0; i < kNumBuilds; i++) {
    threads.emplace_back([&cas, &builds, &downloads, i, this]() {
      downloads[i] = cas->DownloadFile(builds[i], target_dir_,
                                       "artifact-img-" + builds[i].id);
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  for (const Result<std::string>& download : downloads) {
    EXPECT_THAT(download, IsOk());
  }
  std::vector<std::vector<std::string>> args;
  for (const std::string& line : Lines(ReadFile(cas_output_filepath_))) {
    args.push_back(Args(line));
  }
  ASSERT_THAT(args, SizeIs(kNumBuilds));
  for (const DeviceBuild& build : builds) {
    std::string digest = DigestOf(build, "artifact-img-" + build.id);
    std::string invocation_id =
        fmt::format("-invocation-id=caller=caller,bid={},branch={},flavor={}",
                    build.id, build.branch, build.target);
    EXPECT_THAT(args, Contains(AllOf(Contains("-digest=" + digest),
                                     Contains(invocation_id))))
        << build.id;
  }
}

TEST_F(CasDownloaderTests, KeepsAnInvocationIdWithMoreThanTheCaller) {
  downloader_path_ = FakeDownloaderForDigests("invocation-id");
  std::unique_ptr<CasDownloader> cas =
      CasUsingConfig("invocation-id=caller=caller,bid=preset");
  ASSERT_THAT(cas, Not(Eq(nullptr)));
  const CasDigests digests =
      MakeCasDigests({{"_chunked_artifact-img-1", "artifact-img-1@id:target"}});
  digests_fetcher_.digests = digests;

  EXPECT_THAT(cas->DownloadFile(MakeDeviceBuild("id_1", "target_1", "branch"),
                                target_dir_, "artifact-img-1"),
              IsOk());
  EXPECT_THAT(cas->DownloadFile(MakeDeviceBuild("id_2", "target_2", "branch"),
                                target_dir_, "artifact-img-1"),
              IsOk());

  std::vector<std::string> lines = Lines(ReadFile(cas_output_filepath_));
  ASSERT_THAT(lines, SizeIs(2));
  for (const std::string& line : lines) {
    EXPECT_THAT(Args(line),
                Contains("-invocation-id=caller=caller,bid=preset"));
  }
}

TEST_F(CasDownloaderTests, AddsNoInvocationIdIfNotConfigured) {
  downloader_path_ = FakeDownloaderForDigests("invocation-id");
  std::unique_ptr<CasDownloader> cas = CasUsingConfig();
  ASSERT_THAT(cas, Not(Eq(nullptr)));
  const CasDigests digests =
      MakeCasDigests({{"_chunked_artifact-img-1", "artifact-img-1@id:target"}});
  digests_fetcher_.digests = digests;

  EXPECT_THAT(cas->DownloadFile(MakeDeviceBuild("id_1", "target_1", "branch"),
                                target_dir_, "artifact-img-1"),
              IsOk());
  EXPECT_THAT(cas->DownloadFile(MakeDeviceBuild("id_2", "target_2", "branch"),
                                target_dir_, "artifact-img-1"),
              IsOk());

  std::vector<std::string> lines = Lines(ReadFile(cas_output_filepath_));
  ASSERT_THAT(lines, SizeIs(2));
  for (const std::string& line : lines) {
    EXPECT_THAT(line, Not(HasSubstr("-invocation-id")));
  }
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

}  // namespace cuttlefish
