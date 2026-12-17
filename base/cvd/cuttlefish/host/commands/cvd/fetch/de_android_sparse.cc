//
// Copyright (C) 2019 The Android Open Source Project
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

#include "cuttlefish/host/commands/cvd/fetch/de_android_sparse.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "android-base/file.h"
#include "sparse/sparse.h"

#include "cuttlefish/host/libs/image_aggregator/sparse_image.h"
#include "cuttlefish/posix/rename.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

#ifndef O_BINARY
#define O_BINARY 0
#endif

Result<void> ConvertToRawImageNoBinary(const std::string& image_path) {
  std::string tmp_raw_image_path = image_path + ".raw";

  // simg2img logic to convert sparse image to raw image.
  std::unique_ptr<struct sparse_file, decltype(&sparse_file_destroy)> s(
      nullptr, &sparse_file_destroy);
  const int out = open(tmp_raw_image_path.c_str(),
                       O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0664);
  CF_EXPECTF(out >= 0, "Cannot open output file '{}': {}", tmp_raw_image_path,
             StrError());
  absl::Cleanup close_out = [out]() { close(out); };

  int in = open(image_path.c_str(), O_RDONLY | O_BINARY);
  CF_EXPECTF(in >= 0, "Cannot open input file '{}': {}", image_path,
             StrError());
  absl::Cleanup close_in = [in]() { close(in); };

  s.reset(sparse_file_import(in, true, false));
  CF_EXPECTF(s.get() != nullptr, "Failed to read sparse file '{}'", image_path);

  CF_EXPECTF(lseek(out, 0, SEEK_SET) != -1, "lseek failed on '{}': {}",
             tmp_raw_image_path, StrError(errno));

  CF_EXPECTF(sparse_file_write(s.get(), out, false, false, false) >= 0,
             "Cannot write output file '{}'", image_path);

  // Replace the original sparse image with the raw image.
  CF_EXPECTF(unlink(image_path.c_str()) != -1, "Unable to delete '{}': {}",
             image_path, StrError(errno));

  CF_EXPECT(Rename(tmp_raw_image_path, image_path));

  return {};
}

}  // namespace

Result<void> DeAndroidSparse2(const std::vector<std::string>& image_files) {
  for (const auto& file : image_files) {
    if (!CF_EXPECT(IsSparseImage(file))) {
      continue;
    }
    CF_EXPECT(ConvertToRawImageNoBinary(file));
  }
  return {};
}

}  // namespace cuttlefish
