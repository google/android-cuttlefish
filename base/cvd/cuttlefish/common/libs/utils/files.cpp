/*
 * Copyright (C) 2017 The Android Open Source Project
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

#include "cuttlefish/common/libs/utils/files.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iosfwd>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "android-base/file.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/common/libs/utils/in_sandbox.h"
#include "cuttlefish/common/libs/utils/users.h"
#include "cuttlefish/files/copy.h"
#include "cuttlefish/files/directory_contents.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_device_id.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/link_or_copy.h"
#include "cuttlefish/files/recursively_remove_directory.h"
#include "cuttlefish/io/string.h"
#include "cuttlefish/posix/realpath.h"
#include "cuttlefish/posix/remove.h"
#include "cuttlefish/posix/rename.h"
#include "cuttlefish/posix/stat.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/result/result.h"

#ifdef __APPLE__
#define off64_t off_t
#define ftruncate64 ftruncate
#endif

namespace cuttlefish {

Result<bool> CanHardLink(const std::string& source,
                         const std::string& destination) {
  return CF_EXPECT(FileDeviceId(source)) ==
         CF_EXPECT(FileDeviceId(destination));
}

bool FileHasContent(const std::string& path) { return FileSize(path) > 0; }

Result<void> LinkOrCopyDirectoryContentsRecursively(
    const std::string& source, const std::string& destination) {
  CF_EXPECTF(DirectoryExists(source), "Source '{}' is not a directory", source);

  CF_EXPECT(EnsureDirectoryExists(destination, 0755));

  auto linker_or_copier =
      [&source,
       &destination](const std::string& filepath) mutable -> Result<void> {
    const std::string src_path = filepath;
    const std::string dst_path =
        destination + "/" + filepath.substr(source.size() + 1);
    if (DirectoryExists(src_path)) {
      CF_EXPECT(EnsureDirectoryExists(dst_path));
      return {};
    }
    const bool overwrite_existing = true;
    CF_EXPECT(LinkOrCopy(src_path, dst_path, overwrite_existing));
    return {};
  };
  CF_EXPECT(WalkDirectory(source, linker_or_copier));

  return {};
}

Result<void> MoveDirectoryContents(const std::string& source,
                                   const std::string& destination) {
  CF_EXPECTF(DirectoryExists(source), "Source '{}' is not a directory", source);
  CF_EXPECT(EnsureDirectoryExists(destination));

  bool should_rename = CF_EXPECT(CanRename(source, destination));
  std::vector<std::string> contents = CF_EXPECT(DirectoryContents(source));
  for (const std::string& filepath : contents) {
    std::string src_filepath = source + "/" + filepath;
    std::string dst_filepath = destination + "/" + filepath;
    if (should_rename) {
      CF_EXPECT(Rename(src_filepath, dst_filepath));
    } else {
      CF_EXPECTF(Copy(src_filepath, dst_filepath), "copy {} to {} failed.",
                 src_filepath, dst_filepath);
    }
  }

  return {};
}

Result<std::vector<std::string>> DirectoryContentsPaths(
    const std::string& path) {
  std::vector<std::string> result = CF_EXPECT(DirectoryContents(path));
  for (std::string& filename : result) {
    filename = fmt::format("{}/{}", path, filename);
  }
  return result;
}

Result<void> EnsureDirectoryExists(const std::string& directory_path,
                                   const mode_t mode,
                                   const std::string& group_name) {
  if (DirectoryExists(directory_path, /* follow_symlinks */ true)) {
    return {};
  }
  if (FileExists(directory_path, false) && !FileExists(directory_path, true)) {
    // directory_path is a link to a path that doesn't exist. This could happen
    // after executing certain cvd subcommands.
    CF_EXPECTF(RemoveFile(directory_path), "Can't remove broken link: {}",
               directory_path);
  }
  const auto parent_dir = android::base::Dirname(directory_path);
  if (parent_dir.size() > 1) {
    CF_EXPECT(EnsureDirectoryExists(parent_dir, mode, group_name));
  }
  VLOG(1) << "Setting up " << directory_path;
  if (mkdir(directory_path.c_str(), mode) < 0) {
    if (errno == EEXIST) {
      CF_EXPECTF(DirectoryExists(directory_path, /* follow_symlinks */ true),
                 "\"{}\" exists and is not a directory", directory_path);
      return {};
    }
    return CF_ERRNO("Failed to create directory: \"" << directory_path << "\""
                                                     << strerror(errno));
  }
  // TODO(schuffelen): Find an alternative for host-sandboxing mode
  if (InSandbox()) {
    return {};
  }

  absl::string_view open_path = directory_path;
  while (open_path.size() > 1 && open_path.back() == '/') {
    open_path.remove_suffix(1);
  }
  Fd dir_fd = CF_EXPECTF(
      Fd::Open(open_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC),
      "Failed to open directory \"{}\"", directory_path);
  CF_EXPECTF(dir_fd.Chmod(mode), "Failed to set permission on {}: {}",
             directory_path, dir_fd.StrError());

  if (!group_name.empty()) {
    CF_EXPECT(ChangeGroup(directory_path, group_name));
  }

  return {};
}

// Link might be a directory. Clean that up and create a link from target to
// link
Result<void> EnsureSymlink(const std::string& target, const std::string& link) {
  if (DirectoryExists(link, /* follow_symlinks */ false)) {
    CF_EXPECTF(RecursivelyRemoveDirectory(link),
               "Failed to remove legacy directory \"{}\"", link);
  } else if (FileExists(link, /* follow_symlinks */ false)) {
    CF_EXPECTF(RemoveFile(link), "Failed to remove file \"{}\": {}", link,
               StrError());
  }
  CF_EXPECT(Symlink(target, link));
  return {};
}

Result<void> ChangeGroup(const std::string& path,
                         const std::string& group_name) {
  auto groupId = GroupIdFromName(group_name);

  if (groupId == -1) {
    return CF_ERRF("Failed to get group id: {}", group_name);
  }

  if (chown(path.c_str(), -1, groupId) != 0) {
    return CF_ERRNO("Failed to set group for path: "
                    << path << ", " << group_name << ", " << strerror(errno));
  }

  return {};
}

std::string AbsolutePath(absl::string_view path) {
  if (path.empty()) {
    return {};
  }
  if (path[0] == '/') {
    return std::string(path);
  }

  Result<std::string> real_cwd = RealPath(".");
  if (!real_cwd.has_value()) {
    LOG(WARNING) << "Could not get real path for current directory \".\": "
                 << real_cwd.error();
    return {};
  }
  return absl::StrCat(*real_cwd, "/", path);
}

off_t FileSize(const std::string& path) {
  static auto get_size = [](const struct stat& st) { return st.st_size; };
  return Stat(path).transform(get_size).value_or(0);
}

Result<uid_t> FileOwner(const std::string& path) {
  return CF_EXPECT(Stat(path)).st_uid;
}

bool MakeFileExecutable(const std::string& path) {
  VLOG(0) << "Making " << path << " executable";
  return chmod(path.c_str(), S_IRWXU) == 0;
}

Result<std::chrono::system_clock::time_point> FileModificationTime(
    const std::string& path) {
  struct stat st = CF_EXPECT(Stat(path));
#ifdef __APPLE__
  std::chrono::seconds seconds(st.st_mtimespec.tv_sec);
#else
  std::chrono::seconds seconds(st.st_mtim.tv_sec);
#endif
  return std::chrono::system_clock::time_point(seconds);
}

Result<void> RenameFile(const std::string& current_filepath,
                        const std::string& target_filepath) {
  if (current_filepath != target_filepath) {
    CF_EXPECT(Rename(current_filepath, target_filepath));
  }
  return {};
}

std::string ReadFile(const std::string& file) {
  std::string contents;
  std::ifstream in(file, std::ios::in | std::ios::binary);
  in.seekg(0, std::ios::end);
  if (in.fail()) {
    // TODO(schuffelen): Return a failing Result instead
    return "";
  }
  if (in.tellg() == std::ifstream::pos_type(-1)) {
    PLOG(ERROR) << "Failed to seek on " << file;
    return "";
  }
  contents.resize(in.tellg());
  in.seekg(0, std::ios::beg);
  if (!contents.empty()) {
    in.read(&contents[0], contents.size());
  }
  in.close();
  return (contents);
}

Result<std::string> ReadFileContents(const std::string& path) {
  CF_EXPECTF(FileExists(path), "The file at '{}' does not exist.", path);
  Fd file = CF_EXPECT(Fd::Open(path, O_RDONLY));
  return CF_EXPECT(ReadToString(file));
}

Result<std::vector<uint8_t>> ReadBinaryFileContents(const std::string& path) {
  CF_EXPECTF(FileExists(path), "The file at '{}' does not exist.", path);
  Fd file = CF_EXPECT(Fd::Open(path, O_RDONLY));
  constexpr size_t kChunkSize = 1 << 16;
  std::vector<uint8_t> contents(kChunkSize);
  size_t pos = 0;
  uint64_t data_read = 0;
  while ((data_read = CF_EXPECT(
              file.Read(contents.data() + pos, contents.size() - pos))) > 0) {
    pos += data_read;
    if (pos == contents.size()) {
      contents.resize(contents.size() + kChunkSize);
    }
  }
  contents.resize(pos);
  return contents;
}

std::string CurrentDirectory() {
  std::vector<char> process_wd(1 << 12, ' ');
  while (getcwd(process_wd.data(), process_wd.size()) == nullptr) {
    if (errno == ERANGE) {
      process_wd.resize(process_wd.size() * 2, ' ');
    } else {
      PLOG(ERROR) << "getcwd failed";
      return "";
    }
  }
  // Will find the null terminator and size the string appropriately.
  return std::string(process_wd.data());
}

Result<std::string> FindFile(const std::string& path,
                             const std::string& target_name) {
  std::string ret;
  auto callback = [&ret, &target_name](
                      const std::string& filename) mutable -> Result<void> {
    if (android::base::Basename(filename) == target_name) {
      ret = filename;
    }
    return {};
  };
  CF_EXPECT(WalkDirectory(path, callback));
  CF_EXPECTF(!ret.empty(), "No file matching '{}' found in '{}'", target_name,
             path);
  return ret;
}

// Recursively enumerate files in |dir|, and invoke the callback function with
// path to each file/directory.
Result<void> WalkDirectory(const std::string& dir,
                           const WalkDirectoryCallback& callback) {
  for (const std::string& filename : CF_EXPECT(DirectoryContents(dir))) {
    auto file_path = dir + "/";
    file_path.append(filename);
    CF_EXPECT(callback(file_path));
    if (DirectoryExists(file_path)) {
      CF_EXPECT(WalkDirectory(file_path, callback));
    }
  }
  return {};
}

Result<void> WalkDirectoryFiles(const std::string& dir,
                                const WalkDirectoryCallback& callback) {
  for (const std::string& filename : CF_EXPECT(DirectoryContents(dir))) {
    auto file_path = dir + "/";
    file_path.append(filename);
    // Checking the link itself rather than its target keeps a symlink loop
    // from trapping the walk. A symlink to a directory is reported to the
    // callback like any other non-directory entry.
    if (DirectoryExists(file_path, /* follow_symlinks= */ false)) {
      CF_EXPECT(WalkDirectoryFiles(file_path, callback));
    } else {
      CF_EXPECT(callback(file_path));
    }
  }
  return {};
}

std::vector<std::string> Path(const std::string& env_name) {
  // TODO: Assumes a SUS system. Elsewhere we may need to change the delimiter.
  // https://pubs.opengroup.org/onlinepubs/9699919799/basedefs/V1_chap08.html
  return absl::StrSplit(StringFromEnv(env_name).value_or(""), ':');
}

Result<std::string> Search(const std::vector<std::string>& path,
                           absl::string_view name) {
  // TODO: Assumes a SUS system. Elsewhere we may need to change the delimiter.
  // https://pubs.opengroup.org/onlinepubs/9699919799/basedefs/V1_chap08.html
  for (const auto& dir : path) {
    std::string abs_path = absl::StrCat(dir, "/", name);
    if (FileExists(abs_path)) {
      return abs_path;
    }
  }
  return CF_ERRF("Not found: '{}', path '{}'", name, absl::StrJoin(path, ":"));
}

}  // namespace cuttlefish
