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

#include "cuttlefish/io/lz4_legacy.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "lz4.h"

#include "cuttlefish/common/libs/utils/cf_endian.h"  // IWYU pragma: keep
#include "cuttlefish/io/io.h"
#include "cuttlefish/io/read_exact.h"
#include "cuttlefish/io/reader.h"
#include "cuttlefish/io/visitable.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/io/writer.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

constexpr uint32_t kLz4LegacyFrameMagic = 0x184C2102;

class Lz4LegacyReaderImpl : public Reader {
 public:
  Lz4LegacyReaderImpl(std::unique_ptr<Reader> source)
      : source_(std::move(source)) {}

  Result<uint64_t, int> Read(void* buf, uint64_t count) override {
    if (count == 0) {
      return 0;
    }
    while (decompressed_offset_ == decompressed_size_) {
      uint32_t next_word = 0;
      // We should get either an EOF or a 4-byte little-endian header: a block
      // length, a 0 end-of-frame marker, or the magic number of a concatenated
      // LZ4 legacy frame.
      if (CF_EXPECT(source_->Read(reinterpret_cast<char*>(&next_word), 1)) ==
          0) {
        return 0;
      }
      // Now we know it's not an EOF, we need the other 3 bytes.
      CF_EXPECT(
          ReadExact(*source_, reinterpret_cast<char*>(&next_word) + 1, 3));
      next_word = le32toh(next_word);  // NOLINT(misc-include-cleaner)

      if (!in_frame_) {
        CF_EXPECTVF(next_word == kLz4LegacyFrameMagic, EIO,
                    "Expected LZ4 legacy frame magic {:#x}, got {:#x}",
                    kLz4LegacyFrameMagic, next_word);
        in_frame_ = true;
        continue;
      }
      if (next_word == 0) {
        in_frame_ = false;
        continue;
      }
      if (next_word == kLz4LegacyFrameMagic) {
        continue;
      }

      const uint32_t max_compressed_size =
          static_cast<uint32_t>(LZ4_compressBound(kLz4LegacyFrameBlockSize));
      CF_EXPECTVF(next_word <= max_compressed_size, EIO,
                  "LZ4 legacy block size {} exceeds maximum {}", next_word,
                  max_compressed_size);

      compressed_.resize(next_word);
      CF_EXPECT(ReadExact(*source_, compressed_.data(), next_word));
      if (decompressed_.size() < kLz4LegacyFrameBlockSize) {
        decompressed_.resize(kLz4LegacyFrameBlockSize);
      }
      const int lz4_length =
          LZ4_decompress_safe(compressed_.data(), decompressed_.data(),
                              compressed_.size(), decompressed_.size());
      CF_EXPECTVF(lz4_length >= 0, EIO, "decompress error {}", lz4_length);
      decompressed_size_ = static_cast<size_t>(lz4_length);
      decompressed_offset_ = 0;
    }
    const uint64_t len =
        std::min<uint64_t>(count, decompressed_size_ - decompressed_offset_);
    memcpy(buf, decompressed_.data() + decompressed_offset_, len);
    decompressed_offset_ += len;
    return len;
  }

  Result<void> Visit(IoVisitor& visitor) override {
    CF_EXPECT(visitor.Accept(*this));
    return {};
  }

 private:
  std::unique_ptr<Reader> source_;
  std::vector<char> compressed_;
  std::vector<char> decompressed_;
  size_t decompressed_size_ = 0;
  size_t decompressed_offset_ = 0;
  bool in_frame_ = true;
};

class Lz4LegacyWriterImpl : public Writer {
 public:
  Lz4LegacyWriterImpl(std::unique_ptr<Writer> sink) : sink_(std::move(sink)) {}

  Result<uint64_t, int> Write(const void* buf, uint64_t count) override {
    CF_EXPECTVF(!footer_written_, EBADF,
                "Write called after LZ4 frame was closed, given {}", count);
    uint64_t to_write = std::min<uint64_t>(count, kLz4LegacyFrameBlockSize);

    if (to_write > 0) {
      compressed_.resize(LZ4_compressBound(to_write));
      int compressed_size = LZ4_compress_default(
          reinterpret_cast<const char*>(buf), compressed_.data(), to_write,
          compressed_.size());
      CF_EXPECTVF(compressed_size > 0, EINVAL,
                  "LZ4 compression of {} bytes failed", to_write);

      CF_EXPECT(WriteExactBinary<uint32_t>(
          *sink_, htole32(compressed_size)));  // NOLINT(misc-include-cleaner)
      CF_EXPECT(WriteExact(*sink_, compressed_.data(), compressed_size));
    }

    if (count <= kLz4LegacyFrameBlockSize) {
      CF_EXPECT(WriteExactBinary<uint32_t>(*sink_, 0));
      footer_written_ = true;
    }

    return to_write;
  }

  Result<void> Visit(IoVisitor& visitor) override {
    CF_EXPECT(visitor.Accept(*this));
    return {};
  }

 private:
  std::unique_ptr<Writer> sink_;
  std::vector<char> compressed_;
  bool footer_written_ = false;
};

}  // namespace

Result<std::unique_ptr<Reader>> Lz4LegacyReader(
    std::unique_ptr<Reader> source) {
  CF_EXPECT(source.get());
  uint32_t magic = le32toh(CF_EXPECT(ReadExactBinary<uint32_t>(*source)));
  CF_EXPECT_EQ(magic, kLz4LegacyFrameMagic);
  return std::make_unique<Lz4LegacyReaderImpl>(std::move(source));
}

Result<std::unique_ptr<Writer>> Lz4LegacyWriter(std::unique_ptr<Writer> sink) {
  CF_EXPECT(sink.get());
  const uint32_t magic_le = htole32(kLz4LegacyFrameMagic);
  CF_EXPECT(WriteExactBinary(*sink, magic_le));
  return std::make_unique<Lz4LegacyWriterImpl>(std::move(sink));
}

}  // namespace cuttlefish
