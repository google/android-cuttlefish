//
// Copyright (C) 2026 The Android Open Source Project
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

#include "cuttlefish/host/libs/web/cas/cas_digests_fetcher.h"

#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fmt/core.h"
#include "fmt/format.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/device_build_string.h"
#include "cuttlefish/host/libs/web/build_api.h"
#include "cuttlefish/io/owning_in_memory_io.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using testing::ElementsAre;
using testing::Eq;
using testing::HasSubstr;
using testing::Pair;
using testing::UnorderedElementsAre;

using FileReaderFn = std::function<Result<std::unique_ptr<ReaderSeeker>>(
    const DeviceBuild&, const std::string&)>;

class FakeBuildApi : public BuildApi<DeviceBuildString, DeviceBuild> {
 public:
  Result<DeviceBuild> GetBuild(const DeviceBuildString&) override {
    return CF_ERR("not used");
  }

  Result<std::string> DownloadFile(const DeviceBuild&, const std::string&,
                                   const std::string&) override {
    return CF_ERR("not used");
  }

  Result<std::unique_ptr<ReaderSeeker>> FileReader(
      const DeviceBuild& build, const std::string& artifact_name) override {
    {
      std::lock_guard<std::mutex> lock(mutex);
      requested_artifacts.push_back(artifact_name);
      requested_builds.push_back(build.id + ":" + build.target);
    }
    CF_EXPECT(file_reader != nullptr, "No FileReader handler set up");
    return CF_EXPECT(file_reader(build, artifact_name));
  }

  FileReaderFn file_reader;
  std::mutex mutex;
  std::vector<std::string> requested_artifacts;
  // As "build_id:build_target".
  std::vector<std::string> requested_builds;
};

DeviceBuild MakeBuild(const std::string& id, const std::string& target) {
  return DeviceBuild{
      .id = id,
      .target = target,
  };
}

std::string DigestsJsonForBuild(const DeviceBuild& build) {
  return fmt::format(
      R"({{
        "cas_instance": "instance_{0}",
        "cas_service": "addr_{1}",
        "files": {{
          "_chunked_img.zip": "digest@{0}:{1}",
          "img.zip": "plain@{0}:{1}"
        }}
      }})",
      build.id, build.target);
}

TEST(BuildApiCasDigestsFetcherTest, ReadsAndParsesDigestsFromFileReader) {
  FakeBuildApi build_api;
  build_api.file_reader =
      [](const DeviceBuild& build,
         const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);

  const CasDigests* digests =
      CF_ASSERT(fetcher.GetDigests(MakeBuild("id_1", "target_1")));

  ASSERT_NE(digests, nullptr);
  EXPECT_EQ(digests->cas_instance, "instance_id_1");
  EXPECT_EQ(digests->cas_addr, "addr_target_1");
  EXPECT_THAT(
      digests->digests,
      UnorderedElementsAre(Pair("_chunked_img.zip", "digest@id_1:target_1"),
                           Pair("img.zip", "plain@id_1:target_1")));
  EXPECT_THAT(build_api.requested_artifacts, ElementsAre(kCasDigestsFilename));
  EXPECT_THAT(build_api.requested_builds, ElementsAre("id_1:target_1"));
}

TEST(BuildApiCasDigestsFetcherTest, CachesDigestsPerBuildWhenInterleaved) {
  FakeBuildApi build_api;
  build_api.file_reader =
      [](const DeviceBuild& build,
         const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build_1 = MakeBuild("id_1", "target_1");
  // Same target as build_1, different build id.
  const DeviceBuild build_2 = MakeBuild("id_2", "target_1");
  // Same build id as build_1, different target.
  const DeviceBuild build_3 = MakeBuild("id_1", "target_2");

  const CasDigests* d1_first = CF_ASSERT(fetcher.GetDigests(build_1));
  const CasDigests* d2_first = CF_ASSERT(fetcher.GetDigests(build_2));
  const CasDigests* d3_first = CF_ASSERT(fetcher.GetDigests(build_3));
  const CasDigests* d1_second = CF_ASSERT(fetcher.GetDigests(build_1));
  const CasDigests* d2_second = CF_ASSERT(fetcher.GetDigests(build_2));
  const CasDigests* d3_second = CF_ASSERT(fetcher.GetDigests(build_3));

  EXPECT_EQ(d1_first, d1_second);
  EXPECT_EQ(d2_first, d2_second);
  EXPECT_EQ(d3_first, d3_second);
  EXPECT_EQ(d1_first->digests.at("img.zip"), "plain@id_1:target_1");
  EXPECT_EQ(d2_first->digests.at("img.zip"), "plain@id_2:target_1");
  EXPECT_EQ(d3_first->digests.at("img.zip"), "plain@id_1:target_2");
  EXPECT_THAT(build_api.requested_builds,
              ElementsAre("id_1:target_1", "id_2:target_1", "id_1:target_2"));
}

TEST(BuildApiCasDigestsFetcherTest, DoesNotRetryAFailedFetch) {
  FakeBuildApi build_api;
  build_api.file_reader =
      [](const DeviceBuild& build,
         const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    if (build.id == "no_digests") {
      return CF_ERR("This build has no digests");
    }
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild failing_build = MakeBuild("no_digests", "target");
  const DeviceBuild working_build = MakeBuild("id", "target");

  EXPECT_THAT(fetcher.GetDigests(failing_build),
              IsErrorAndMessage(HasSubstr("This build has no digests")));
  EXPECT_THAT(fetcher.GetDigests(failing_build),
              IsErrorAndMessage(HasSubstr("This build has no digests")));
  EXPECT_THAT(fetcher.GetDigests(working_build), IsOk());

  EXPECT_THAT(build_api.requested_builds,
              ElementsAre("no_digests:target", "id:target"));
}

TEST(BuildApiCasDigestsFetcherTest, FailsOnInvalidDigestsJson) {
  const std::map<std::string, std::string> contents_by_build = {
      {"not_json", "{ not json"},
      {"array", "[]"},
      {"string", R"("error")"},
      {"number", "1"},
      {"no_files", R"({"cas_instance": "i", "cas_service": "s"})"},
      {"no_instance", R"({"cas_service": "s", "files": {}})"},
      {"no_service", R"({"cas_instance": "i", "files": {}})"},
      {"files_not_object",
       R"({"cas_instance": "i", "cas_service": "s", "files": []})"},
      {"digest_not_string",
       R"({"cas_instance": "i", "cas_service": "s",
           "files": {"_chunked_img.zip": {}}})"},
      {"instance_not_string",
       R"({"cas_instance": [], "cas_service": "s",
           "files": {"_chunked_img.zip": "digest"}})"},
      {"service_not_string",
       R"({"cas_instance": "i", "cas_service": 42,
           "files": {"_chunked_img.zip": "digest"}})"},
  };
  FakeBuildApi build_api;
  build_api.file_reader =
      [&contents_by_build](
          const DeviceBuild& build,
          const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    return std::make_unique<OwningInMemoryIo>(contents_by_build.at(build.id));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);

  for (const auto& [build_id, contents] : contents_by_build) {
    EXPECT_THAT(fetcher.GetDigests(MakeBuild(build_id, "target")), IsError())
        << build_id;
  }
}

TEST(BuildApiCasDigestsFetcherTest, FailsWhenFileReaderReturnsNull) {
  FakeBuildApi build_api;
  build_api.file_reader = [](const DeviceBuild&, const std::string&)
      -> Result<std::unique_ptr<ReaderSeeker>> { return nullptr; };
  BuildApiCasDigestsFetcher fetcher(build_api);

  EXPECT_THAT(fetcher.GetDigests(MakeBuild("id", "target")), IsError());
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForABuildFetchOnce) {
  constexpr int kNumCallers = 8;
  std::promise<void> release_fetch;
  std::shared_future<void> fetch_released = release_fetch.get_future().share();
  FakeBuildApi build_api;
  build_api.file_reader =
      [fetch_released](
          const DeviceBuild& build,
          const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    CF_EXPECT(fetch_released.wait_for(std::chrono::seconds(30)) ==
                  std::future_status::ready,
              "The digests fetch was never released");
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build = MakeBuild("id", "target");

  std::vector<Result<const CasDigests*>> results(kNumCallers);
  std::vector<std::thread> threads;
  for (int i = 0; i < kNumCallers; i++) {
    threads.emplace_back([&fetcher, &build, &results, i]() {
      results[i] = fetcher.GetDigests(build);
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  release_fetch.set_value();
  for (std::thread& thread : threads) {
    thread.join();
  }

  ASSERT_THAT(results[0], IsOk());
  const CasDigests* expected = *results[0];
  for (int i = 0; i < kNumCallers; i++) {
    ASSERT_THAT(results[i], IsOkAndValue(expected));
  }
  EXPECT_EQ(expected->digests.at("img.zip"), "plain@id:target");
  EXPECT_THAT(build_api.requested_builds, ElementsAre("id:target"));
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForABuildShareAFailedFetch) {
  constexpr int kNumCallers = 8;
  std::promise<void> release_fetch;
  std::shared_future<void> fetch_released = release_fetch.get_future().share();
  FakeBuildApi build_api;
  build_api.file_reader =
      [fetch_released](
          const DeviceBuild&,
          const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    CF_EXPECT(fetch_released.wait_for(std::chrono::seconds(30)) ==
                  std::future_status::ready,
              "The digests fetch was never released");
    return CF_ERR("This build has no digests");
  };
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build = MakeBuild("no_digests", "target");

  std::vector<Result<const CasDigests*>> results(kNumCallers);
  std::vector<std::thread> threads;
  for (int i = 0; i < kNumCallers; i++) {
    threads.emplace_back([&fetcher, &build, &results, i]() {
      results[i] = fetcher.GetDigests(build);
    });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  release_fetch.set_value();
  for (std::thread& thread : threads) {
    thread.join();
  }

  for (const Result<const CasDigests*>& result : results) {
    EXPECT_THAT(result,
                IsErrorAndMessage(HasSubstr("This build has no digests")));
  }
  EXPECT_THAT(build_api.requested_builds, ElementsAre("no_digests:target"));
}

TEST(BuildApiCasDigestsFetcherTest, SlowFetchDoesNotBlockOtherBuilds) {
  std::promise<void> slow_started;
  std::future<void> slow_started_future = slow_started.get_future();
  std::promise<void> release_slow;
  std::shared_future<void> slow_released = release_slow.get_future().share();
  FakeBuildApi build_api;
  build_api.file_reader =
      [&slow_started, slow_released](
          const DeviceBuild& build,
          const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    if (build.id == "slow") {
      slow_started.set_value();
      CF_EXPECT(slow_released.wait_for(std::chrono::seconds(30)) ==
                    std::future_status::ready,
                "The slow fetch was never released");
    }
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);

  std::future<Result<const CasDigests*>> slow_fetch = std::async(
      std::launch::async,
      [&fetcher]() { return fetcher.GetDigests(MakeBuild("slow", "target")); });
  ASSERT_THAT(slow_started_future.wait_for(std::chrono::seconds(30)),
              Eq(std::future_status::ready));

  std::future<Result<const CasDigests*>> fast_fetch = std::async(
      std::launch::async,
      [&fetcher]() { return fetcher.GetDigests(MakeBuild("fast", "target")); });
  std::future_status fast_status =
      fast_fetch.wait_for(std::chrono::seconds(20));
  release_slow.set_value();

  EXPECT_THAT(fast_status, Eq(std::future_status::ready))
      << "Fetch for another build waited for the slow fetch";
  const CasDigests* fast = CF_ASSERT(fast_fetch.get());
  const CasDigests* slow = CF_ASSERT(slow_fetch.get());
  EXPECT_EQ(fast->digests.at("img.zip"), "plain@fast:target");
  EXPECT_EQ(slow->digests.at("img.zip"), "plain@slow:target");
  EXPECT_THAT(build_api.requested_builds,
              ElementsAre("slow:target", "fast:target"));
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForDifferentBuilds) {
  constexpr int kNumBuilds = 8;
  FakeBuildApi build_api;
  build_api.file_reader =
      [](const DeviceBuild& build,
         const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
    return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
  };
  BuildApiCasDigestsFetcher fetcher(build_api);

  std::vector<DeviceBuild> builds;
  for (int i = 0; i < kNumBuilds; i++) {
    builds.push_back(
        MakeBuild(fmt::format("id_{}", i), fmt::format("target_{}", i)));
  }

  std::vector<Result<const CasDigests*>> results(kNumBuilds);
  std::vector<std::thread> threads;
  for (int i = 0; i < kNumBuilds; i++) {
    threads.emplace_back([&fetcher, &builds, &results, i]() {
      results[i] = fetcher.GetDigests(builds[i]);
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }

  for (int i = 0; i < kNumBuilds; i++) {
    const CasDigests* digests = CF_ASSERT(results[i]);
    EXPECT_EQ(digests->cas_instance, fmt::format("instance_id_{}", i));
    EXPECT_EQ(digests->digests.at("img.zip"),
              fmt::format("plain@id_{0}:target_{0}", i));
  }
}

}  // namespace
}  // namespace cuttlefish
