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

#pragma once

#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "cuttlefish/host/libs/web/android_build.h"
#include "cuttlefish/host/libs/web/android_build_string/device_build_string.h"
#include "cuttlefish/host/libs/web/build_api.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

// The name of the file, published with each Android Build build, that lists
// the CAS digests of the build's artifacts.
inline constexpr char kCasDigestsFilename[] = "cas_digests.json";

// The contents of a build's cas_digests.json.
struct CasDigests {
  std::string cas_instance;
  std::string cas_addr;
  // By filename in CAS, e.g. "_chunked_<artifact_name>".
  std::map<std::string, std::string> digests;
};

// Fetches the CAS digests of Android Build builds.
class CasDigestsFetcher {
 public:
  virtual ~CasDigestsFetcher() = default;
  // Returns the digests of `build`. The returned pointer stays valid for the
  // lifetime of this object. Implementations must be safe to call concurrently.
  virtual Result<const CasDigests*> GetDigests(const DeviceBuild& build) = 0;
};

// Fetches and caches each build's cas_digests.json through a BuildApi.
//
// Each build's cas_digests.json is read and parsed at most once per build
// (build id and target), even if that fails. GetDigests may be called
// concurrently for the same or different builds: concurrent callers for the
// same build wait on the single fetch, while callers for other builds are not
// blocked.
class BuildApiCasDigestsFetcher : public CasDigestsFetcher {
 public:
  // `digests_source` must outlive this object. Its FileReader is called
  // concurrently when GetDigests is called concurrently for different builds,
  // so it must be safe to call concurrently as well.
  explicit BuildApiCasDigestsFetcher(
      BuildApi<DeviceBuildString, DeviceBuild>& digests_source);
  ~BuildApiCasDigestsFetcher() override = default;

  Result<const CasDigests*> GetDigests(const DeviceBuild& build) override;

 private:
  Result<CasDigests> FetchDigests(const DeviceBuild& build);

  // The digests of one build, fetched at most once.
  struct DigestsEntry {
    std::once_flag fetch_once;
    Result<CasDigests> digests;
    // Serializes concurrent copies of the error in `digests`, if any.
    std::mutex error_copy_mutex;
  };

  BuildApi<DeviceBuildString, DeviceBuild>& digests_source_;
  std::mutex digests_mutex_;
  // Keyed by build id and build target. Guarded by `digests_mutex_`, but not
  // the entries themselves: they are never removed or moved, so they can be
  // used without holding the mutex.
  std::map<std::pair<std::string, std::string>, DigestsEntry> digests_;
};

}  // namespace cuttlefish
