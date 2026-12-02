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

#include "cuttlefish/host/libs/avb/parser.h"

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/strings/string_view.h"
#include "libavb/libavb.h"

#include "cuttlefish/io/read_exact.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {

/* static */ Result<AvbParser> AvbParser::Parse(ReaderSeeker& source) {
  const uint64_t offset =
      CF_EXPECT(source.SeekEnd(-static_cast<int64_t>(sizeof(AvbFooter))));
  CF_EXPECT_GT(offset, 0, "Source is too short");
  const AvbFooter footer_in = CF_EXPECT(ReadExactBinary<AvbFooter>(source));
  AvbFooter footer;
  CF_EXPECT(avb_footer_validate_and_byteswap(&footer_in, &footer));

  // Match libavb's VBMETA_MAX_SIZE (64 KiB) to avoid unbounded allocations on
  // malformed footers.
  constexpr uint64_t kMaxVbmetaSize = 64 * 1024;
  CF_EXPECT_LE(footer.vbmeta_size, kMaxVbmetaSize, "vbmeta_size too large");
  CF_EXPECT_LE(footer.vbmeta_size, offset, "vbmeta_size exceeds source");
  CF_EXPECT_LE(footer.vbmeta_offset, offset - footer.vbmeta_size,
               "vbmeta_offset out of bounds");

  std::vector<uint8_t> vbmeta(footer.vbmeta_size);
  CF_EXPECT(PReadExact(source, reinterpret_cast<char*>(vbmeta.data()),
                       vbmeta.size(), footer.vbmeta_offset));
  const AvbVBMetaVerifyResult verify_vbmeta =
      avb_vbmeta_image_verify(vbmeta.data(), vbmeta.size(), nullptr, nullptr);
  switch (verify_vbmeta) {
    case AVB_VBMETA_VERIFY_RESULT_OK:
    case AVB_VBMETA_VERIFY_RESULT_OK_NOT_SIGNED:
      break;
    default:
      return CF_ERRF("Vbmeta verification failed: '{}'",
                     avb_vbmeta_verify_result_to_string(verify_vbmeta));
  }
  // Validate all descriptors up front: avb_property_lookup() leaves its output
  // struct uninitialized if avb_descriptor_foreach() fails on corrupt data.
  CF_EXPECT(avb_descriptor_foreach(
                vbmeta.data(), vbmeta.size(),
                [](const AvbDescriptor*, void*) { return true; }, nullptr),
            "Invalid AVB descriptors");
  // TODO: schuffelen - validate public key from vbmeta

  return AvbParser(std::move(vbmeta));
}

Result<std::string> AvbParser::LookupProperty(absl::string_view key) const {
  CF_EXPECT(!key.empty(), "Property key must not be empty");
  size_t value_size = 0;
  const char* const property = avb_property_lookup(
      vbmeta_.data(), vbmeta_.size(), key.data(), key.size(), &value_size);
  CF_EXPECT(property != nullptr, "Property not found: " << key);
  return std::string(property, value_size);
}

AvbParser::AvbParser(std::vector<uint8_t> vbmeta)
    : vbmeta_(std::move(vbmeta)) {}

}  // namespace cuttlefish
