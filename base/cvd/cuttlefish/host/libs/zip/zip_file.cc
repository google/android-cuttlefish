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

#include <fcntl.h>
#include <stdint.h>
#include <sys/stat.h>

#include <memory>
#include <string>
#include <utility>

#include "absl/strings/string_view.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/host/libs/zip/libzip_cc/archive.h"
#include "cuttlefish/host/libs/zip/libzip_cc/seekable_source.h"
#include "cuttlefish/host/libs/zip/libzip_cc/writable_source.h"
#include "cuttlefish/io/copy.h"
#include "cuttlefish/io/native_filesystem.h"
#include "cuttlefish/io/reader_seeker.h"
#include "cuttlefish/io/writer_seeker.h"
#include "cuttlefish/posix/stat.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<ReadableZip> ZipOpenRead(const std::string& fs_path) {
  return CF_EXPECT(ZipOpenReadWrite(fs_path));
}

Result<WritableZip> ZipOpenReadWrite(const std::string& fs_path) {
  WritableZipSource source = CF_EXPECT(WritableZipSource::FromFile(fs_path));
  return CF_EXPECT(WritableZip::FromSource(
      std::move(source), WritableZip::OpenBehavior::KeepIfExists));
}

Result<void> AddFile(WritableZip& zip, const std::string& fs_path) {
  CF_EXPECT(AddFileAt(zip, fs_path, fs_path));
  return {};
}

Result<void> AddFileAt(WritableZip& zip, const std::string& fs_path,
                       const std::string& zip_path) {
  // Check Stat() before opening so FIFOs, sockets, and device nodes are
  // rejected without open() side effects (e.g. unblocking FIFO writers).
  const struct stat pre_stat = CF_EXPECT(Stat(fs_path));
  CF_EXPECTF(S_ISREG(pre_stat.st_mode), "'{}' is not a regular file", fs_path);

  // Open once with O_NONBLOCK | O_NOCTTY and re-verify S_ISREG via fstat on
  // the open descriptor so WritableZip::Finalize reads the verified inode with
  // no TOCTOU window.
  Fd fd = CF_EXPECT(
      Fd::Open(fs_path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
  const struct stat file_stat = CF_EXPECT(fd.Fstat());
  CF_EXPECTF(S_ISREG(file_stat.st_mode), "'{}' is not a regular file", fs_path);

  SeekableZipSource source = CF_EXPECT(
      SeekableZipSource::FromCallbacks(std::make_unique<Fd>(std::move(fd))));
  CF_EXPECT(zip.AddFile(zip_path, std::move(source)));
  return {};
}

Result<void> ExtractFile(ReadableZip& zip, absl::string_view zip_path,
                         const std::string& host_path) {
  std::unique_ptr<ReaderSeeker> reader = CF_EXPECT(zip.OpenReadOnly(zip_path));
  CF_EXPECT(reader.get());

  NativeFilesystem fs;
  (void)fs.DeleteFile(host_path);
  std::unique_ptr<WriterSeeker> writer = CF_EXPECT(fs.CreateFile(host_path));
  CF_EXPECT(writer.get());

  CF_EXPECT(SparseCopy(*reader, *writer));

  if (Result<uint32_t> attr = zip.FileAttributes(zip_path); attr.has_value()) {
    // The fetcher must occasionally download archives from Android 10 or 11
    // which incorrectly had the file attributes set to 0. To remedy this
    // set them to a safe 0640.
    if (*attr == 0) {
      *attr = 0640;
    }
    CF_EXPECT_EQ(chmod(host_path.c_str(), *attr), 0, StrError());
  }
  return {};
}

}  // namespace cuttlefish
