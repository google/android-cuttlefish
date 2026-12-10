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

#include <memory>
#include <string>

#include "gmock/gmock.h"

#include "cuttlefish/host/libs/web/build_api.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

template <typename StringType, typename BuildType>
class MockBuildApi : public BuildApi<StringType, BuildType> {
 public:
  MOCK_METHOD(Result<BuildType>, GetBuild, (const StringType&), (override));
  MOCK_METHOD(Result<std::string>, DownloadFile,
              (const BuildType&, const std::string&, const std::string&),
              (override));
  MOCK_METHOD(Result<std::unique_ptr<ReaderSeeker>>, FileReader,
              (const BuildType&, const std::string&), (override));
};

}  // namespace cuttlefish
