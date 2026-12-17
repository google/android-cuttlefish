/*
 * Copyright (C) 2024 The Android Open Source Project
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

#include "cuttlefish/host/commands/cvd/instances/data_viewer.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>

#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "absl/log/check.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/signals.h"
#include "cuttlefish/host/commands/cvd/instances/cvd_persistent_data.pb.h"
#include "cuttlefish/io/string.h"
#include "cuttlefish/io/write_exact.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<SharedFD> DataViewer::LockBackingFile(int op) const {
  Fd fd =
      CF_EXPECT(Fd::Open(backing_file_, O_CREAT | O_RDWR | O_CLOEXEC, 0640));
  CF_EXPECTF(fd.Flock(op),
             "Failed to acquire lock for instance database backing file: {}",
             fd.StrError());
  return fd;
}

Result<cvd::PersistentData> DataViewer::LoadData(SharedFD fd) const {
  const std::string str =
      CF_EXPECT(ReadToString(*fd), "Failed to read from backing file");
  cvd::PersistentData data;
  CF_EXPECT(data.ParseFromString(str));
  return std::move(data);
}

Result<void> DataViewer::StoreData(SharedFD fd,
                                   const cvd::PersistentData& data) {
  std::string str;
  CF_EXPECT(data.SerializeToString(&str), "Failed to serialize data");
  // Block signals while writing to the instance database file. This reduces
  // the chances of corrupting the file.
  sigset_t all_signals;  // NOLINT(misc-include-cleaner): <signal.h>
  sigfillset(&all_signals);
  SignalMasker blocker(all_signals);
  // Overwrite the file contents, don't append.
  CF_EXPECTF(fd->Truncate(0), "Failed to truncate fd: {}", fd->StrError());
  CF_EXPECTF(fd->LSeek(0, SEEK_SET) >= 0, "Failed to seek to 0: {}",
             fd->StrError());
  CF_EXPECT(WriteExact(*fd, str), "Failed to write to backing file");
  return {};
}

DataViewer::DeadlockProtector::DeadlockProtector(const DataViewer& dv)
    : mtx_(dv.lock_map_mtx_), map_(dv.lock_held_by_) {
  std::lock_guard lock(mtx_);
  CHECK(!map_[std::this_thread::get_id()])
      << "Detected deadlock due to method reentry";
  map_[std::this_thread::get_id()] = true;
}

DataViewer::DeadlockProtector::~DeadlockProtector() {
  std::lock_guard lock(mtx_);
  map_[std::this_thread::get_id()] = false;
}

}  // namespace cuttlefish
