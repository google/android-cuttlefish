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

#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "json/value.h"

#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/device_build_string.h"
#include "cuttlefish/host/libs/web/build_api.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

Result<CasDigests> ParseCasDigests(const Json::Value& json) {
  // Checked first: jsoncpp aborts when looking up members of other values.
  CF_EXPECT(json.isObject(), "cas_digests.json corrupted, not a JSON object");
  for (const char* key : {"cas_instance", "cas_service", "files"}) {
    CF_EXPECTF(json.isMember(key),
               "cas_digests.json corrupted, missing the '{}' field", key);
  }
  for (const char* key : {"cas_instance", "cas_service"}) {
    CF_EXPECTF(json[key].isString(),
               "cas_digests.json corrupted, the '{}' field is not a string",
               key);
  }
  const Json::Value& files = json["files"];
  CF_EXPECT(files.isObject(),
            "cas_digests.json corrupted, the 'files' field is not an object");
  CasDigests cas_digests{
      .cas_instance = json["cas_instance"].asString(),
      .cas_addr = json["cas_service"].asString(),
  };
  for (const std::string& filename : files.getMemberNames()) {
    CF_EXPECTF(files[filename].isString(),
               "cas_digests.json corrupted, the digest of '{}' is not a string",
               filename);
    cas_digests.digests[filename] = files[filename].asString();
  }
  return cas_digests;
}

}  // namespace

BuildApiCasDigestsFetcher::BuildApiCasDigestsFetcher(
    BuildApi<DeviceBuildString, DeviceBuild>& digests_source)
    : digests_source_(digests_source) {}

Result<const CasDigests*> BuildApiCasDigestsFetcher::GetDigests(
    const DeviceBuild& build) {
  DigestsEntry* entry = nullptr;
  {
    std::lock_guard<std::mutex> lock(digests_mutex_);
    entry = &digests_[std::make_pair(build.id, build.target)];
  }
  // Only the first caller for a build fetches its digests, while the other
  // callers for that build wait. Callers for other builds are not blocked. A
  // failed fetch is not retried, like in Tradefed's CasDigestStore: the
  // artifacts of that build are then downloaded from elsewhere.
  std::call_once(entry->fetch_once, [this, &build, entry]() {
    entry->digests = FetchDigests(build);
  });
  // Not modified after call_once returns, so it can be read without a lock.
  const Result<CasDigests>& digests = entry->digests;
  if (digests.has_value()) {
    return &*digests;
  }
  // Every caller reports the error, so each gets a copy. Copies are made one
  // at a time: copying a StackTraceError reads its std::stringstream messages,
  // which libc++ updates even through const access.
  std::lock_guard<std::mutex> lock(entry->error_copy_mutex);
  return tl::unexpected(digests.error());
}

Result<CasDigests> BuildApiCasDigestsFetcher::FetchDigests(
    const DeviceBuild& build) {
  std::unique_ptr<ReaderSeeker> reader =
      CF_EXPECTF(digests_source_.FileReader(build, kCasDigestsFilename),
                 "Failed to open '{}'.", kCasDigestsFilename);
  CF_EXPECTF(reader.get() != nullptr, "Null reader for '{}'.",
             kCasDigestsFilename);
  Json::Value cas_digests = CF_EXPECTF(
      LoadFromFile(*reader), "Failed to read '{}'.", kCasDigestsFilename);
  return CF_EXPECT(ParseCasDigests(cas_digests));
}

}  // namespace cuttlefish
