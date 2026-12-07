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
#include <future>
#include <latch>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fmt/core.h"
#include "fmt/format.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/device_build_string.h"
#include "cuttlefish/host/libs/web/mock_build_api.h"
#include "cuttlefish/io/owning_in_memory_io.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using testing::AllOf;
using testing::Eq;
using testing::Field;
using testing::HasSubstr;
using testing::InSequence;
using testing::Pair;
using testing::StrictMock;
using testing::UnorderedElementsAre;

auto IsBuild(const std::string& id, const std::string& target) {
  return AllOf(Field(&DeviceBuild::id, id),
               Field(&DeviceBuild::target, target));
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

Result<std::unique_ptr<ReaderSeeker>> ReaderForBuild(const DeviceBuild& build,
                                                     const std::string&) {
  return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
}

TEST(BuildApiCasDigestsFetcherTest, ReadsAndParsesDigestsFromFileReader) {
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  EXPECT_CALL(build_api,
              FileReader(IsBuild("id_1", "target_1"), kCasDigestsFilename))
      .WillOnce(ReaderForBuild);
  BuildApiCasDigestsFetcher fetcher(build_api);

  const CasDigests* digests = CF_ASSERT(
      fetcher.GetDigests(DeviceBuild{.id = "id_1", .target = "target_1"}));

  ASSERT_NE(digests, nullptr);
  EXPECT_EQ(digests->cas_instance, "instance_id_1");
  EXPECT_EQ(digests->cas_addr, "addr_target_1");
  EXPECT_THAT(
      digests->digests,
      UnorderedElementsAre(Pair("_chunked_img.zip", "digest@id_1:target_1"),
                           Pair("img.zip", "plain@id_1:target_1")));
}

TEST(BuildApiCasDigestsFetcherTest, CachesDigestsPerBuildWhenInterleaved) {
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  {
    InSequence seq;
    EXPECT_CALL(build_api,
                FileReader(IsBuild("id_1", "target_1"), kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
    EXPECT_CALL(build_api,
                FileReader(IsBuild("id_2", "target_1"), kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
    EXPECT_CALL(build_api,
                FileReader(IsBuild("id_1", "target_2"), kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
  }
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build_1{.id = "id_1", .target = "target_1"};
  // Same target as build_1, different build id.
  const DeviceBuild build_2{.id = "id_2", .target = "target_1"};
  // Same build id as build_1, different target.
  const DeviceBuild build_3{.id = "id_1", .target = "target_2"};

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
}

TEST(BuildApiCasDigestsFetcherTest, DoesNotRetryAFailedFetch) {
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  {
    InSequence seq;
    EXPECT_CALL(build_api, FileReader(IsBuild("no_digests", "target"),
                                      kCasDigestsFilename))
        .WillOnce(
            [](const DeviceBuild&,
               const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
              return CF_ERR("This build has no digests");
            });
    EXPECT_CALL(build_api,
                FileReader(IsBuild("id", "target"), kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
  }
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild failing_build{.id = "no_digests", .target = "target"};
  const DeviceBuild working_build{.id = "id", .target = "target"};

  EXPECT_THAT(fetcher.GetDigests(failing_build),
              IsErrorAndMessage(HasSubstr("This build has no digests")));
  EXPECT_THAT(fetcher.GetDigests(failing_build),
              IsErrorAndMessage(HasSubstr("This build has no digests")));
  EXPECT_THAT(fetcher.GetDigests(working_build), IsOk());
}

struct InvalidDigestsCase {
  std::string name;
  std::string contents;
};

class InvalidDigestsJsonTest
    : public testing::TestWithParam<InvalidDigestsCase> {};

TEST_P(InvalidDigestsJsonTest, ReturnsError) {
  const InvalidDigestsCase& test_case = GetParam();
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  EXPECT_CALL(build_api, FileReader(IsBuild(test_case.name, "target"),
                                    kCasDigestsFilename))
      .WillOnce([&test_case](const DeviceBuild&, const std::string&)
                    -> Result<std::unique_ptr<ReaderSeeker>> {
        return std::make_unique<OwningInMemoryIo>(test_case.contents);
      });
  BuildApiCasDigestsFetcher fetcher(build_api);

  EXPECT_THAT(
      fetcher.GetDigests(DeviceBuild{.id = test_case.name, .target = "target"}),
      IsError());
}

INSTANTIATE_TEST_SUITE_P(
    BuildApiCasDigestsFetcherTest, InvalidDigestsJsonTest,
    testing::Values(
        InvalidDigestsCase{.name = "not_json", .contents = "{ not json"},
        InvalidDigestsCase{.name = "array", .contents = "[]"},
        InvalidDigestsCase{.name = "string", .contents = R"("error")"},
        InvalidDigestsCase{.name = "number", .contents = "1"},
        InvalidDigestsCase{
            .name = "no_files",
            .contents = R"({"cas_instance": "i", "cas_service": "s"})"},
        InvalidDigestsCase{.name = "no_instance",
                           .contents = R"({"cas_service": "s", "files": {}})"},
        InvalidDigestsCase{.name = "no_service",
                           .contents = R"({"cas_instance": "i", "files": {}})"},
        InvalidDigestsCase{
            .name = "files_not_object",
            .contents = R"({"cas_instance": "i", "cas_service": "s",
                            "files": []})"},
        InvalidDigestsCase{
            .name = "digest_not_string",
            .contents = R"({"cas_instance": "i", "cas_service": "s",
                            "files": {"_chunked_img.zip": {}}})"},
        InvalidDigestsCase{
            .name = "instance_not_string",
            .contents = R"({"cas_instance": [], "cas_service": "s",
                            "files": {"_chunked_img.zip": "digest"}})"},
        InvalidDigestsCase{
            .name = "service_not_string",
            .contents = R"({"cas_instance": "i", "cas_service": 42,
                            "files": {"_chunked_img.zip": "digest"}})"}),
    [](const testing::TestParamInfo<InvalidDigestsCase>& info) {
      return info.param.name;
    });

TEST(BuildApiCasDigestsFetcherTest, FailsWhenFileReaderReturnsNull) {
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  EXPECT_CALL(build_api,
              FileReader(IsBuild("id", "target"), kCasDigestsFilename))
      .WillOnce(
          [](const DeviceBuild&,
             const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
            return nullptr;
          });
  BuildApiCasDigestsFetcher fetcher(build_api);

  EXPECT_THAT(fetcher.GetDigests(DeviceBuild{.id = "id", .target = "target"}),
              IsError());
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForABuildFetchOnce) {
  constexpr int kNumCallers = 8;
  std::latch start_latch(kNumCallers);
  std::promise<void> fetch_started;
  std::future<void> fetch_started_future = fetch_started.get_future();
  std::promise<void> release_fetch;
  std::shared_future<void> fetch_released = release_fetch.get_future().share();
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  EXPECT_CALL(build_api,
              FileReader(IsBuild("id", "target"), kCasDigestsFilename))
      .WillOnce([&fetch_started, fetch_released](const DeviceBuild& build,
                                                 const std::string&)
                    -> Result<std::unique_ptr<ReaderSeeker>> {
        fetch_started.set_value();
        CF_EXPECT(fetch_released.wait_for(std::chrono::seconds(30)) ==
                      std::future_status::ready,
                  "The digests fetch was never released");
        return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
      });
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build{.id = "id", .target = "target"};

  std::vector<Result<const CasDigests*>> results(kNumCallers);
  std::vector<std::thread> threads;
  threads.reserve(kNumCallers);
  for (int i = 0; i < kNumCallers; i++) {
    threads.emplace_back([&fetcher, &build, &start_latch, &results, i]() {
      start_latch.arrive_and_wait();
      results[i] = fetcher.GetDigests(build);
    });
  }
  EXPECT_THAT(fetch_started_future.wait_for(std::chrono::seconds(30)),
              Eq(std::future_status::ready));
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
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForABuildShareAFailedFetch) {
  constexpr int kNumCallers = 8;
  std::latch start_latch(kNumCallers);
  std::promise<void> fetch_started;
  std::future<void> fetch_started_future = fetch_started.get_future();
  std::promise<void> release_fetch;
  std::shared_future<void> fetch_released = release_fetch.get_future().share();
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  EXPECT_CALL(build_api,
              FileReader(IsBuild("no_digests", "target"), kCasDigestsFilename))
      .WillOnce(
          [&fetch_started, fetch_released](
              const DeviceBuild&,
              const std::string&) -> Result<std::unique_ptr<ReaderSeeker>> {
            fetch_started.set_value();
            CF_EXPECT(fetch_released.wait_for(std::chrono::seconds(30)) ==
                          std::future_status::ready,
                      "The digests fetch was never released");
            return CF_ERR("This build has no digests");
          });
  BuildApiCasDigestsFetcher fetcher(build_api);
  const DeviceBuild build{.id = "no_digests", .target = "target"};

  std::vector<Result<const CasDigests*>> results(kNumCallers);
  std::vector<std::thread> threads;
  threads.reserve(kNumCallers);
  for (int i = 0; i < kNumCallers; i++) {
    threads.emplace_back([&fetcher, &build, &start_latch, &results, i]() {
      start_latch.arrive_and_wait();
      results[i] = fetcher.GetDigests(build);
    });
  }
  EXPECT_THAT(fetch_started_future.wait_for(std::chrono::seconds(30)),
              Eq(std::future_status::ready));
  release_fetch.set_value();
  for (std::thread& thread : threads) {
    thread.join();
  }

  for (const Result<const CasDigests*>& result : results) {
    EXPECT_THAT(result,
                IsErrorAndMessage(HasSubstr("This build has no digests")));
  }
}

TEST(BuildApiCasDigestsFetcherTest, SlowFetchDoesNotBlockOtherBuilds) {
  std::promise<void> slow_started;
  std::future<void> slow_started_future = slow_started.get_future();
  std::promise<void> release_slow;
  std::shared_future<void> slow_released = release_slow.get_future().share();
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  {
    InSequence seq;
    EXPECT_CALL(build_api,
                FileReader(IsBuild("slow", "target"), kCasDigestsFilename))
        .WillOnce([&slow_started, slow_released](const DeviceBuild& build,
                                                 const std::string&)
                      -> Result<std::unique_ptr<ReaderSeeker>> {
          slow_started.set_value();
          CF_EXPECT(slow_released.wait_for(std::chrono::seconds(30)) ==
                        std::future_status::ready,
                    "The slow fetch was never released");
          return std::make_unique<OwningInMemoryIo>(DigestsJsonForBuild(build));
        });
    EXPECT_CALL(build_api,
                FileReader(IsBuild("fast", "target"), kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
  }
  BuildApiCasDigestsFetcher fetcher(build_api);

  std::future<Result<const CasDigests*>> slow_fetch =
      std::async(std::launch::async, [&fetcher]() {
        return fetcher.GetDigests(
            DeviceBuild{.id = "slow", .target = "target"});
      });
  ASSERT_THAT(slow_started_future.wait_for(std::chrono::seconds(30)),
              Eq(std::future_status::ready));

  std::future<Result<const CasDigests*>> fast_fetch =
      std::async(std::launch::async, [&fetcher]() {
        return fetcher.GetDigests(
            DeviceBuild{.id = "fast", .target = "target"});
      });
  std::future_status fast_status =
      fast_fetch.wait_for(std::chrono::seconds(20));
  release_slow.set_value();

  EXPECT_THAT(fast_status, Eq(std::future_status::ready))
      << "Fetch for another build waited for the slow fetch";
  const CasDigests* fast = CF_ASSERT(fast_fetch.get());
  const CasDigests* slow = CF_ASSERT(slow_fetch.get());
  EXPECT_EQ(fast->digests.at("img.zip"), "plain@fast:target");
  EXPECT_EQ(slow->digests.at("img.zip"), "plain@slow:target");
}

TEST(BuildApiCasDigestsFetcherTest, ConcurrentCallsForDifferentBuilds) {
  constexpr int kNumBuilds = 8;
  std::latch start_latch(kNumBuilds);
  StrictMock<MockBuildApi<DeviceBuildString, DeviceBuild>> build_api;
  std::vector<DeviceBuild> builds;
  builds.reserve(kNumBuilds);
  for (int i = 0; i < kNumBuilds; i++) {
    builds.push_back(DeviceBuild{.id = fmt::format("id_{}", i),
                                 .target = fmt::format("target_{}", i)});
    EXPECT_CALL(build_api,
                FileReader(IsBuild(builds.back().id, builds.back().target),
                           kCasDigestsFilename))
        .WillOnce(ReaderForBuild);
  }
  BuildApiCasDigestsFetcher fetcher(build_api);

  std::vector<Result<const CasDigests*>> results(kNumBuilds);
  std::vector<std::thread> threads;
  threads.reserve(kNumBuilds);
  for (int i = 0; i < kNumBuilds; i++) {
    threads.emplace_back([&fetcher, &builds, &start_latch, &results, i]() {
      start_latch.arrive_and_wait();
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
