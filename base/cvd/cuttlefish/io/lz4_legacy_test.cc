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

#include <stddef.h>

#include <memory>
#include <string>
#include <utility>

#include "absl/strings/string_view.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/io/in_memory_fs.h"
#include "cuttlefish/io/owning_in_memory_io.h"
#include "cuttlefish/io/reader.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/io/reader_writer_seeker.h"
#include "cuttlefish/io/string.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/io/writer.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/expect.h"
#include "cuttlefish/result/result_matchers.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

static constexpr absl::string_view kTestFile = "filename.lz4";

Result<std::string> CompressFrame(const absl::string_view data,
                                  const bool include_footer) {
  InMemoryFilesystem fs;
  std::unique_ptr<ReaderWriterSeeker> writer_sink =
      CF_EXPECT(fs.CreateFile(kTestFile));
  std::unique_ptr<Writer> writer =
      CF_EXPECT(Lz4LegacyWriter(std::move(writer_sink)));
  if (data.empty()) {
    CF_EXPECT_EQ(CF_EXPECT(writer->Write("", 0)), 0);
  } else {
    CF_EXPECT(WriteExact(*writer, data.data(), data.size()));
  }
  std::unique_ptr<ReaderSeeker> raw_reader =
      CF_EXPECT(fs.OpenReadOnly(kTestFile));
  std::string compressed = CF_EXPECT(ReadToString(*raw_reader));
  if (!include_footer) {
    CF_EXPECT_GE(compressed.size(), 4);
    CF_EXPECT_EQ(compressed.substr(compressed.size() - 4),
                 std::string("\0\0\0\0", 4));
    compressed.resize(compressed.size() - 4);
  }
  return compressed;
}

TEST(Lz4LegacyTest, RoundTrip) {
  std::string original_data =
      "This is some test data to compress and decompress.";
  static constexpr int kTimesToDuplicate = 10;
  for (int i = 0; i < kTimesToDuplicate; ++i) {
    original_data += original_data;
  }

  InMemoryFilesystem fs;

  std::unique_ptr<ReaderWriterSeeker> writer_sink =
      CF_ASSERT(fs.CreateFile(kTestFile));
  std::unique_ptr<Writer> writer =
      CF_ASSERT(Lz4LegacyWriter(std::move(writer_sink)));

  EXPECT_THAT(writer->Write(original_data.data(), original_data.size()),
              IsOkAndValue(original_data.size()));

  std::unique_ptr<ReaderSeeker> reader_source =
      CF_ASSERT(fs.OpenReadOnly(kTestFile));
  std::unique_ptr<Reader> reader =
      CF_ASSERT(Lz4LegacyReader(std::move(reader_source)));

  EXPECT_THAT(ReadToString(*reader), IsOkAndValue(original_data));
}

TEST(Lz4LegacyTest, MultipleBlocks) {
  static constexpr size_t kTotalSize = 10 << 20;
  const std::string original_data(kTotalSize, 'a');

  InMemoryFilesystem fs;

  std::unique_ptr<ReaderWriterSeeker> writer_sink =
      CF_ASSERT(fs.CreateFile(kTestFile));
  std::unique_ptr<Writer> writer =
      CF_ASSERT(Lz4LegacyWriter(std::move(writer_sink)));

  EXPECT_THAT(WriteExact(*writer, original_data.data(), original_data.size()),
              IsOk());

  std::unique_ptr<ReaderSeeker> reader_source =
      CF_ASSERT(fs.OpenReadOnly(kTestFile));
  std::unique_ptr<Reader> reader =
      CF_ASSERT(Lz4LegacyReader(std::move(reader_source)));

  EXPECT_THAT(ReadToString(*reader), IsOkAndValue(original_data));
}

TEST(Lz4LegacyTest, RejectsWriteAfterFooter) {
  std::unique_ptr<Writer> writer =
      CF_ASSERT(Lz4LegacyWriter(std::make_unique<OwningInMemoryIo>()));

  // A small write triggers the footer
  std::string data = "some data";
  EXPECT_THAT(writer->Write(data.data(), data.size()),
              IsOkAndValue(data.size()));

  // Future writes should fail
  EXPECT_THAT(writer->Write(data.data(), data.size()), IsError());
}

TEST(Lz4LegacyTest, ExactlyBlockSizeTriggersFooter) {
  InMemoryFilesystem fs;

  std::unique_ptr<ReaderWriterSeeker> writer_sink =
      CF_ASSERT(fs.CreateFile(kTestFile));
  std::unique_ptr<Writer> writer =
      CF_ASSERT(Lz4LegacyWriter(std::move(writer_sink)));

  std::string data(kLz4LegacyFrameBlockSize, 'x');
  EXPECT_THAT(writer->Write(data.data(), data.size()),
              IsOkAndValue(kLz4LegacyFrameBlockSize));

  // It should be closed now; try adding a bit more.
  EXPECT_THAT(writer->Write("more", 4), IsError());

  // Verify it can be read back
  std::unique_ptr<ReaderSeeker> reader_source =
      CF_ASSERT(fs.OpenReadOnly(kTestFile));
  std::unique_ptr<Reader> reader =
      CF_ASSERT(Lz4LegacyReader(std::move(reader_source)));

  EXPECT_THAT(ReadToString(*reader), IsOkAndValue(data));
}

TEST(Lz4LegacyTest, ConcatenatedFramesWithoutFooter) {
  const std::string part1 = "first vendor ramdisk payload";
  const std::string part2 = "second vendor ramdisk payload";
  const std::string combined =
      CF_ASSERT(CompressFrame(part1, /*include_footer=*/false)) +
      CF_ASSERT(CompressFrame("", /*include_footer=*/false)) +
      CF_ASSERT(CompressFrame(part2, /*include_footer=*/false));

  std::unique_ptr<Reader> reader =
      CF_ASSERT(Lz4LegacyReader(std::make_unique<OwningInMemoryIo>(combined)));

  EXPECT_THAT(ReadToString(*reader), IsOkAndValue(part1 + part2));
}

TEST(Lz4LegacyTest, ConcatenatedFramesWithAndMixedFooters) {
  const std::string part1 = "first frame with footer";
  const std::string part2 = "second frame without footer";
  const std::string part3 = "third frame with footer";

  const std::string with_footers =
      CF_ASSERT(CompressFrame(part1, /*include_footer=*/true)) +
      CF_ASSERT(CompressFrame("", /*include_footer=*/true)) +
      CF_ASSERT(CompressFrame(part3, /*include_footer=*/true));
  std::unique_ptr<Reader> reader1 = CF_ASSERT(
      Lz4LegacyReader(std::make_unique<OwningInMemoryIo>(with_footers)));
  EXPECT_THAT(ReadToString(*reader1), IsOkAndValue(part1 + part3));

  const std::string mixed =
      CF_ASSERT(CompressFrame(part1, /*include_footer=*/true)) +
      CF_ASSERT(CompressFrame(part2, /*include_footer=*/false));
  std::unique_ptr<Reader> reader2 =
      CF_ASSERT(Lz4LegacyReader(std::make_unique<OwningInMemoryIo>(mixed)));
  EXPECT_THAT(ReadToString(*reader2), IsOkAndValue(part1 + part2));
}

TEST(Lz4LegacyTest, ConcatenatedMultiBlockFrames) {
  static constexpr size_t kLargeSize = 10 << 20;
  const std::string part1(kLargeSize, 'a');
  const std::string part2(1 << 20, 'b');
  const std::string combined =
      CF_ASSERT(CompressFrame(part1, /*include_footer=*/false)) +
      CF_ASSERT(CompressFrame(part2, /*include_footer=*/false));

  std::unique_ptr<Reader> reader =
      CF_ASSERT(Lz4LegacyReader(std::make_unique<OwningInMemoryIo>(combined)));

  EXPECT_THAT(ReadToString(*reader), IsOkAndValue(part1 + part2));
}

TEST(Lz4LegacyTest, RejectsInvalidDataAfterFooter) {
  const std::string frame =
      CF_ASSERT(CompressFrame("payload", /*include_footer=*/true));

  const std::string with_trailing_garbage =
      frame + std::string("\x04\x22\x4d\x18", 4);
  std::unique_ptr<Reader> reader1 = CF_ASSERT(Lz4LegacyReader(
      std::make_unique<OwningInMemoryIo>(with_trailing_garbage)));
  EXPECT_THAT(ReadToString(*reader1), IsError());

  const std::string with_truncated_header = frame + std::string("\x02\x21", 2);
  std::unique_ptr<Reader> reader2 = CF_ASSERT(Lz4LegacyReader(
      std::make_unique<OwningInMemoryIo>(with_truncated_header)));
  EXPECT_THAT(ReadToString(*reader2), IsError());
}

TEST(Lz4LegacyTest, RejectsInvalidBlockSize) {
  const std::string frame =
      CF_ASSERT(CompressFrame("payload", /*include_footer=*/false));

  // Standard LZ4 frame magic (0x184D2204) exceeds max legacy compressed block
  // size and is not a legacy frame magic.
  const std::string with_oversized_block =
      frame + std::string("\x04\x22\x4d\x18", 4);
  std::unique_ptr<Reader> reader1 = CF_ASSERT(Lz4LegacyReader(
      std::make_unique<OwningInMemoryIo>(with_oversized_block)));
  EXPECT_THAT(ReadToString(*reader1), IsError());

  // Valid block length (16 bytes) followed by truncated payload (only 4 bytes).
  const std::string with_truncated_block =
      frame + std::string("\x10\x00\x00\x00\x00\x00\x00\x00", 8);
  std::unique_ptr<Reader> reader2 = CF_ASSERT(Lz4LegacyReader(
      std::make_unique<OwningInMemoryIo>(with_truncated_block)));
  EXPECT_THAT(ReadToString(*reader2), IsError());
}

}  // namespace
}  // namespace cuttlefish
