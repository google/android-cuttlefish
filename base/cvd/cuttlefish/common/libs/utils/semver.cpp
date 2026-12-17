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

#include "cuttlefish/common/libs/utils/semver.h"

#include <regex>
#include <tuple>

#include "absl/strings/numbers.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/result/result.h"

namespace cuttlefish {

bool SemVer::IsAtLeast(int major, int minor, int patch) const {
  return std::tie(this->major, this->minor, this->patch) >=
         std::tie(major, minor, patch);
}

Result<SemVer> ParseSemVer(absl::string_view str) {
  // From
  // https://semver.org/#is-there-a-suggested-regular-expression-regex-to-check-a-semver-string:
  std::regex semver_regex(
      R"(^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:-((?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*)(?:\.(?:0|[1-9]\d*|\d*[a-zA-Z-][0-9a-zA-Z-]*))*))?(?:\+([0-9a-zA-Z-]+(?:\.[0-9a-zA-Z-]+)*))?$)");

  absl::string_view::const_iterator begin = str.begin();
  absl::string_view::const_iterator end = str.end();
  std::match_results<absl::string_view::const_iterator> matches;
  CF_EXPECTF(std::regex_match(begin, end, matches, semver_regex),
             "Failed to parse semver from {}", str);

  CF_EXPECT_EQ(matches.size(), 6);

  SemVer semver;
  const absl::string_view major(matches[1].first, matches[1].second);
  CF_EXPECTF(absl::SimpleAtoi(major, &semver.major),
             "Failed to parse int from {}", major);
  const absl::string_view minor(matches[2].first, matches[2].second);
  CF_EXPECTF(absl::SimpleAtoi(minor, &semver.minor),
             "Failed to parse int from {}", minor);
  const absl::string_view patch(matches[3].first, matches[3].second);
  CF_EXPECTF(absl::SimpleAtoi(patch, &semver.patch),
             "Failed to parse int from {}", patch);
  semver.prerelease = matches[4].str();
  semver.build_metadata = matches[5].str();
  return semver;
}

}  // namespace cuttlefish
