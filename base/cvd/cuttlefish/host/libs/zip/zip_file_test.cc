//
// Copyright (C) 2025 The Android Open Source Project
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

#include "cuttlefish/host/libs/zip/zip_file.h"

#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <ios>
#include <string>
#include <utility>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/host/libs/zip/libzip_cc/archive.h"
#include "cuttlefish/host/libs/zip/libzip_cc/seekable_source.h"
#include "cuttlefish/host/libs/zip/zip_string.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::Eq;

class ZipFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string dir_template = ::testing::TempDir() + "/zip_file_testXXXXXX";
    ASSERT_NE(mkdtemp(dir_template.data()), nullptr);
    dir_ = dir_template;
  }

  std::string dir_;
};

// libzip defers reading a source until `Finalize`, where reading a directory
// fails with EISDIR and `zip_source_rollback_write` discards the whole
// archive. A directory that slips through must not take unrelated entries
// down with it.
TEST_F(ZipFileTest, DirectoryDoesNotDiscardOtherEntries) {
  std::string file = dir_ + "/netsim.log";
  ASSERT_THAT(WriteNewFile(file, "log contents"), IsOk());
  std::string subdirectory = dir_ + "/pcap";
  EXPECT_EQ(mkdir(subdirectory.c_str(), 0755), 0);
  std::string zip_path = dir_ + "/out.zip";

  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(zip_path));
  ASSERT_THAT(AddFileAt(zip, file, "netsimd/netsim.log"), IsOk());
  // Callers such as `cvd host_bugreport` log per-entry failures and carry on.
  EXPECT_THAT(AddFileAt(zip, subdirectory, "netsimd/pcap"), IsError());
  ASSERT_THAT(WritableZip::Finalize(std::move(zip)), IsOk());

  ReadableZip readable = CF_ASSERT(ZipOpenRead(zip_path));
  EXPECT_THAT(readable.NumEntries(), IsOkAndValue(Eq(uint64_t{1})));
  EXPECT_THAT(readable.EntryName(0), IsOkAndValue(Eq("netsimd/netsim.log")));
}

TEST_F(ZipFileTest, AddFileAtRejectsFifos) {
  std::string fifo = dir_ + "/pipe";
  ASSERT_EQ(mkfifo(fifo.c_str(), 0600), 0);

  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(dir_ + "/out.zip"));

  EXPECT_THAT(AddFileAt(zip, fifo, "netsimd/pipe"), IsError());
}

TEST_F(ZipFileTest, AddFileAtRejectsMissingFile) {
  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(dir_ + "/out.zip"));

  EXPECT_THAT(AddFileAt(zip, dir_ + "/missing", "netsimd/missing"), IsError());
}

TEST_F(ZipFileTest, AddFileAtFollowsSymlinkToRegularFile) {
  const std::string target = dir_ + "/assemble_cvd.log";
  ASSERT_THAT(WriteNewFile(target, "log contents"), IsOk());
  const std::string link = dir_ + "/assemble_cvd_link.log";
  ASSERT_THAT(Symlink(target, link), IsOk());
  const std::string zip_path = dir_ + "/out.zip";

  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(zip_path));
  ASSERT_THAT(AddFileAt(zip, link, "logs/assemble_cvd.log"), IsOk());
  ASSERT_THAT(WritableZip::Finalize(std::move(zip)), IsOk());

  ReadableZip readable = CF_ASSERT(ZipOpenRead(zip_path));
  EXPECT_THAT(readable.NumEntries(), IsOkAndValue(Eq(uint64_t{1})));
  EXPECT_THAT(readable.EntryName(0), IsOkAndValue(Eq("logs/assemble_cvd.log")));
  SeekableZipSource entry = CF_ASSERT(readable.GetFile(0));
  EXPECT_THAT(ReadToString(entry), IsOkAndValue(Eq("log contents")));
}

TEST_F(ZipFileTest, AddFileAtPinsInodeAcrossReplacement) {
  const std::string file = dir_ + "/assemble_cvd.log";
  ASSERT_THAT(WriteNewFile(file, "original log contents"), IsOk());
  const std::string zip_path = dir_ + "/out.zip";

  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(zip_path));
  ASSERT_THAT(AddFileAt(zip, file, "logs/assemble_cvd.log"), IsOk());

  // Replace the path with a FIFO before Finalize; the pinned fd must still
  // read the original regular file without blocking or failing.
  ASSERT_EQ(unlink(file.c_str()), 0);
  ASSERT_EQ(mkfifo(file.c_str(), 0600), 0);

  ASSERT_THAT(WritableZip::Finalize(std::move(zip)), IsOk());

  ReadableZip readable = CF_ASSERT(ZipOpenRead(zip_path));
  EXPECT_THAT(readable.NumEntries(), IsOkAndValue(Eq(uint64_t{1})));
  SeekableZipSource entry = CF_ASSERT(readable.GetFile(0));
  EXPECT_THAT(ReadToString(entry), IsOkAndValue(Eq("original log contents")));
}

TEST_F(ZipFileTest, AddFileAtHandlesLiveGrowingAndTruncatedFiles) {
  const std::string growing = dir_ + "/growing.log";
  ASSERT_THAT(WriteNewFile(growing, ""), IsOk());
  const std::string shrinking = dir_ + "/shrinking.log";
  ASSERT_THAT(WriteNewFile(shrinking, "initial longer content"), IsOk());
  const std::string zip_path = dir_ + "/out.zip";

  WritableZip zip = CF_ASSERT(ZipOpenReadWrite(zip_path));
  ASSERT_THAT(AddFileAt(zip, growing, "growing.log"), IsOk());
  ASSERT_THAT(AddFileAt(zip, shrinking, "shrinking.log"), IsOk());

  std::ofstream(growing, std::ios::app) << "appended lines";
  ASSERT_EQ(truncate(shrinking.c_str(), 7), 0);

  ASSERT_THAT(WritableZip::Finalize(std::move(zip)), IsOk());

  ReadableZip readable = CF_ASSERT(ZipOpenRead(zip_path));
  EXPECT_THAT(readable.NumEntries(), IsOkAndValue(Eq(uint64_t{2})));
  SeekableZipSource growing_entry = CF_ASSERT(readable.GetFile(0));
  EXPECT_THAT(ReadToString(growing_entry), IsOkAndValue(Eq("appended lines")));
  SeekableZipSource shrinking_entry = CF_ASSERT(readable.GetFile(1));
  EXPECT_THAT(ReadToString(shrinking_entry), IsOkAndValue(Eq("initial")));
}

}  // namespace
}  // namespace cuttlefish
