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

#include "cuttlefish/process/subprocess.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>  // IWYU pragma: keep
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "gtest/gtest.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result_type.h"

namespace cuttlefish {
namespace {

static_assert(std::atomic<int>::is_always_lock_free);
std::atomic<int> g_usr1_count = 0;
std::atomic<int> g_usr1_pipe_fd = -1;

void RecordUsr1(int) {
  const int saved_errno = errno;
  g_usr1_count.fetch_add(1, std::memory_order_relaxed);
  const int fd = g_usr1_pipe_fd.load(std::memory_order_relaxed);
  if (fd >= 0) {
    const char ack = '1';
    (void)write(fd, &ack, 1);
  }
  errno = saved_errno;
}

#ifdef __linux__
bool WaitUntilBlockedInWaitpid(long tid, const std::atomic<bool>& done) {
  const std::string path =
      "/proc/self/task/" + std::to_string(tid) + "/syscall";
  const std::string wait4_prefix = std::to_string(SYS_wait4) + " ";
  while (!done.load()) {
    Result<Fd, int> fd = Fd::Open(path, O_RDONLY);
    if (!fd.has_value()) {
      return false;
    }
    char buf[64] = {};
    if (fd->Read(buf, sizeof(buf) - 1).has_value() &&
        std::strncmp(buf, wait4_prefix.c_str(), wait4_prefix.size()) == 0) {
      return true;
    }
    std::this_thread::yield();
  }
  return false;
}
#endif

TEST(SubprocessWaitTest, RetriesWaitpidOnEintr) {
  g_usr1_count.store(0);

  int usr1_pipe[2] = {-1, -1};
  ASSERT_EQ(pipe(usr1_pipe), 0);
  Fd usr1_read = CF_ASSERT(Fd::Dup(usr1_pipe[0]));
  close(usr1_pipe[0]);
  const int usr1_write_fd = usr1_pipe[1];
  g_usr1_pipe_fd.store(usr1_write_fd);
  absl::Cleanup close_usr1_pipe = [usr1_write_fd]() {
    g_usr1_pipe_fd.store(-1);
    close(usr1_write_fd);
  };

  // Leave sa_flags zero (no SA_RESTART) so SIGUSR1 interrupts waitpid(2).
  struct sigaction new_action = {};
  new_action.sa_handler = RecordUsr1;
  sigemptyset(&new_action.sa_mask);

  struct sigaction old_action = {};
  ASSERT_EQ(sigaction(SIGUSR1, &new_action, &old_action), 0);
  absl::Cleanup restore_action = [&old_action]() {
    sigaction(SIGUSR1, &old_action, nullptr);
  };

  auto [ready_read, ready_write] = CF_ASSERT(Fd::Pipe());
  auto [release_read, release_write] = CF_ASSERT(Fd::Pipe());

  const pid_t child_pid = fork();
  ASSERT_GE(child_pid, 0);
  if (child_pid == 0) {
    usr1_read.Close();
    close(usr1_write_fd);
    ready_read.Close();
    release_write.Close();
    const char ready = '1';
    if (ready_write.Write(&ready, 1).value_or(0) != 1) {
      _exit(2);
    }
    char done = 0;
    (void)release_read.Read(&done, 1);
    _exit(42);
  }

  ready_write.Close();
  release_read.Close();

  Subprocess subprocess(child_pid);
  // NOLINTNEXTLINE(misc-include-cleaner): <pthread.h>
  const pthread_t waiter_pthread = pthread_self();
#ifdef __linux__
  const long waiter_tid = syscall(SYS_gettid);
#endif
  std::atomic<bool> wait_returned = false;
  std::atomic<bool> saw_blocked_in_wait = false;

  std::thread signaler([&, waiter_pthread, ready_read = std::move(ready_read),
                        release_write = std::move(release_write),
                        usr1_read = std::move(usr1_read)]() mutable {
    char ready = 0;
    (void)ready_read.Read(&ready, 1);
    for (int i = 0; i < 3 && !wait_returned.load(); ++i) {
#ifdef __linux__
      if (!WaitUntilBlockedInWaitpid(waiter_tid, wait_returned)) {
        break;
      }
      saw_blocked_in_wait.store(true);
#endif
      if (pthread_kill(waiter_pthread, SIGUSR1) != 0) {
        break;
      }
      char ack = 0;
      if (usr1_read.Read(&ack, 1).value_or(0) != 1) {
        break;
      }
    }
    release_write.Close();
  });

  const int exit_code = subprocess.Wait();
  wait_returned.store(true);
  signaler.join();

  EXPECT_EQ(exit_code, 42);
  EXPECT_EQ(subprocess.pid(), -1);
  EXPECT_EQ(g_usr1_count.load(), 3);
#ifdef __linux__
  EXPECT_TRUE(saw_blocked_in_wait.load());
#endif
}

}  // namespace
}  // namespace cuttlefish
