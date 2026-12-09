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

#include "cuttlefish/host/libs/config/secure_env_weaver.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"

#include "cuttlefish/io/filesystem.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

constexpr absl::string_view kWeaverFlagNeedle = "weaver_fd_out";
constexpr size_t kCarryLen = kWeaverFlagNeedle.size() - 1;
constexpr size_t kChunkSize = 64 * 1024;

}  // namespace

bool SecureEnvSupportsWeaver(absl::string_view secure_env_path,
                             ReadFilesystem& fs) {
  if (secure_env_path.empty()) {
    return true;
  }
  Result<std::unique_ptr<ReaderSeeker>> reader_res =
      fs.OpenReadOnly(secure_env_path);
  if (!reader_res.has_value()) {
    LOG(WARNING) << "Could not open secure_env binary '" << secure_env_path
                 << "' to check Weaver support; assuming Weaver is supported: "
                 << reader_res.error();
    return true;
  }

  std::string buffer(kCarryLen + kChunkSize, '\0');
  size_t carry = 0;
  while (true) {
    Result<uint64_t, int> read_res =
        (*reader_res)->Read(buffer.data() + carry, kChunkSize);
    if (!read_res.has_value()) {
      if (*read_res.error() == EINTR) {
        continue;
      }
      LOG(WARNING)
          << "Failed reading secure_env binary '" << secure_env_path
          << "' to check Weaver support; assuming Weaver is supported: "
          << read_res.error();
      return true;
    }
    const uint64_t bytes_read = *read_res;
    if (bytes_read == 0) {
      return false;
    }
    const size_t valid_len = carry + static_cast<size_t>(bytes_read);
    const absl::string_view window(buffer.data(), valid_len);
    if (window.find(kWeaverFlagNeedle) != absl::string_view::npos) {
      return true;
    }
    carry = std::min(valid_len, kCarryLen);
    std::memmove(buffer.data(), buffer.data() + valid_len - carry, carry);
  }
}

}  // namespace cuttlefish
