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

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/wait.h>  // IWYU pragma: keep
#include <unistd.h>

#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "absl/base/log_severity.h"
#include "absl/log/globals.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "android-base/file.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

#include "cuttlefish/ansi_codes/ansi_codes.h"
#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/files/link_or_copy.h"
#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/host/commands/cvd/cli/command_request.h"
#include "cuttlefish/host/commands/cvd/cli/commands/start.h"
#include "cuttlefish/host/commands/cvd/cli/selector/selector_common_parser.h"
#include "cuttlefish/host/commands/cvd/instances/cvd_persistent_data.pb.h"
#include "cuttlefish/host/commands/cvd/instances/instance_database.h"
#include "cuttlefish/host/commands/cvd/instances/instance_manager.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/host/commands/cvd/instances/lock/instance_lock.h"
#include "cuttlefish/posix/readlink.h"
#include "cuttlefish/posix/strerror.h"
#include "cuttlefish/posix/symlink.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/process/subprocess_options.h"
#include "cuttlefish/result/assert.h"
#include "cuttlefish/result/result.h"
#include "cuttlefish/result/result_matchers.h"

namespace cuttlefish {
namespace {

using ::testing::HasSubstr;

constexpr char kChildRootEnv[] = "CF_START_INTERRUPT_TEST_ROOT";
constexpr std::chrono::seconds kTimeout(10);

class CvdStartInterruptTest : public ::testing::Test {
 protected:
  void SetUp() override { CF_ASSERT(InitEnv()); }

  void TearDown() override {
    if (child_.has_value() && child_->pid() > 0) {
      (void)child_->SendSignalToGroup(SIGKILL);
      (void)child_->Wait();
    }
  }

  std::string Path(absl::string_view rel) const {
    return absl::StrCat(temp_dir_.path, "/", rel);
  }

  Result<void> InitEnv() {
    CF_EXPECT(temp_dir_.path[0] != '\0', "TemporaryDir creation failed");
    setenv("CUTTLEFISH_METRICS_TRANSMITTER_PATH",
           Path("metrics_transmitter").c_str(), 1);
    setenv("XDG_DATA_HOME", Path("xdg_data").c_str(), 1);
    setenv("ANDROID_PRODUCT_OUT", Path("slot").c_str(), 1);

    for (absl::string_view dir :
         {"slot/bin", "locks/", "per_user",
          "slot/cuttlefish/instances/cvd-1/logs", "slot/cuttlefish_assembly",
          "cuttlefish-common/bin"}) {
      CF_EXPECT(EnsureDirectoryExists(Path(dir)));
    }
    CF_EXPECT(WriteNewFile(Path("locks/local-instance-1.lock"), "", 0666));
    CF_EXPECT(WriteNewFile(
        Path("slot/cuttlefish_assembly/cuttlefish_config.json"), "{}\n"));
    CF_EXPECT(WriteNewFile(
        Path("slot/bin/cvd_internal_start"),
        absl::StrCat(
            "#!/bin/sh\nprintf 'VIRTUAL_DEVICE_BOOT_COMPLETED\\n' >> '",
            Path("slot/cuttlefish/instances/cvd-1/logs/launcher.log"), "'\n"),
        0755));
    CF_EXPECT(WriteNewFile(
        Path("slot/bin/cvd_internal_stop"),
        absl::StrCat("#!/bin/sh\ntouch '", Path("stop_started"),
                     "'\ni=0\nwhile [ ! -f '", Path("stop_release"),
                     "' ] && [ \"$i\" -lt 1500 ]; do sleep 0.01; i=$((i+1)); "
                     "done\ntouch '",
                     Path("stop_completed"), "'\n"),
        0755));

    // HostPackageSubstitution requires .../cuttlefish-common/bin/cvd, and
    // hosts without /dev/kvm wrap launches with cvd_refresh_groups beside it.
    CF_EXPECT(WriteNewFile(Path("cuttlefish-common/bin/cvd_refresh_groups"),
                           "#!/bin/sh\nbin=$1\nshift 2\nexec \"$bin\" \"$@\"\n",
                           0755));
    const std::string self_exe = CF_EXPECT(ReadLink("/proc/self/exe"));
    CF_EXPECT(LinkOrCopy(self_exe, Path("cuttlefish-common/bin/cvd")));
    const std::string runfiles = absl::StrCat(self_exe, ".runfiles");
    if (DirectoryExists(runfiles)) {
      CF_EXPECT(
          Symlink(runfiles,
                  Path("cuttlefish-common/bin/start_interrupt_test.runfiles")));
    }

    InstanceLockFileManager lock_manager(Path("locks/"));
    InstanceDatabase instance_db(Path("instance_database.binpb"));
    InstanceManager manager(&lock_manager, instance_db, Path("per_user"));
    LocalInstanceGroup group = CF_EXPECT(manager.CreateInstanceGroup(
        InstanceGroupParams{
            .group_name = "cvd_1",
            .instances = {InstanceParams{.instance_id = 1,
                                         .per_instance_name = "1"}},
        },
        InstanceManager::GroupDirectories{
            .home = Path("slot"),
            .host_artifacts_path = Path("slot"),
            .product_out_paths = {Path("slot")},
        }));
    group.SetAllStates(cvd::INSTANCE_STATE_STOPPED);
    CF_EXPECT(manager.UpdateInstanceGroup(group));
    return {};
  }

  void SpawnChild() {
    // MonitorLogs requires isatty(0), so attach a PTY pair as stdio while
    // delivering SIGINT directly via Subprocess::SendSignalToGroup.
    const int raw_pty = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    ASSERT_GE(raw_pty, 0) << StrError();
    ASSERT_EQ(grantpt(raw_pty), 0) << StrError();
    ASSERT_EQ(unlockpt(raw_pty), 0) << StrError();
    const char* slave_name = ptsname(raw_pty);
    ASSERT_NE(slave_name, nullptr) << StrError();
    const SharedFD slave_fd =
        CF_ASSERT(Fd::Open(slave_name, O_RDWR | O_NOCTTY));
    struct winsize ws = {.ws_row = 40, .ws_col = 120};
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/ioctl.h>
    (void)slave_fd->Ioctl(TIOCSWINSZ, &ws);
    pty_fd_ = CF_ASSERT(Fd::Dup(raw_pty));
    close(raw_pty);

    Command cmd(Path("cuttlefish-common/bin/cvd"));
    cmd.AddParameter("--" GTEST_FLAG_PREFIX_ "also_run_disabled_tests")
        .AddParameter("--" GTEST_FLAG_PREFIX_
                      "filter=CvdStartInterruptChild.DISABLED_Entrypoint")
        .UnsetFromEnvironment(GTEST_FLAG_PREFIX_UPPER_ "OUTPUT")
        .UnsetFromEnvironment(GTEST_FLAG_PREFIX_UPPER_ "REPEAT")
        .UnsetFromEnvironment("TESTBRIDGE_TEST_ONLY")
        .UnsetFromEnvironment("TEST_SHARD_INDEX")
        .UnsetFromEnvironment("TEST_SHARD_STATUS_FILE")
        .UnsetFromEnvironment("TEST_TOTAL_SHARDS")
        .UnsetFromEnvironment("TEST_PREMATURE_EXIT_FILE")
        .UnsetFromEnvironment("TEST_WARNINGS_OUTPUT_FILE")
        .UnsetFromEnvironment("XML_OUTPUT_FILE")
        .UnsetFromEnvironment(kChildRootEnv)
        .AddEnvironmentVariable(kChildRootEnv, temp_dir_.path)
        .AddEnvironmentVariable("CVD_IN_SANDBOX", "1")
        .RedirectStdIO(Command::StdIoChannel::kStdIn, slave_fd)
        .RedirectStdIO(Command::StdIoChannel::kStdOut, slave_fd)
        .RedirectStdIO(Command::StdIoChannel::kStdErr, slave_fd);

    child_.emplace(cmd.Start(SubprocessOptions().InGroup(true)));
    ASSERT_TRUE(child_->Started());
  }

  void DrainPty() {
    char buf[4096];
    while (true) {
      const Result<uint64_t, int> n = pty_fd_.Read(buf, sizeof(buf));
      if (!n.has_value() || *n == 0) {
        break;
      }
      output_.append(buf, static_cast<size_t>(*n));
    }
  }

  Result<cvd::InstanceState> StoredState() const {
    const InstanceDatabase instance_db(Path("instance_database.binpb"));
    const LocalInstanceGroup group =
        CF_EXPECT(instance_db.FindGroup({.group_name = "cvd_1"}));
    CF_EXPECT_EQ(group.Instances().size(), 1u);
    return group.Instances()[0].State();
  }

  template <typename Pred>
  void WaitWhileDraining(Pred&& pred, absl::string_view label,
                         bool fail_on_exit = true) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + kTimeout;
    while (std::chrono::steady_clock::now() < deadline) {
      DrainPty();
      if (pred(output_)) {
        return;
      }
      if (fail_on_exit) {
        if (!child_.has_value()) {
          FAIL() << "Child already exited before " << label << ". Output:\n"
                 << output_;
        }
        // NOLINTNEXTLINE(misc-include-cleaner): WEXITED
        const Result<siginfo_t> info = child_->Wait(WNOHANG | WEXITED);
        // NOLINTNEXTLINE(misc-include-cleaner): si_pid
        if (info.has_value() && info->si_pid != 0) {
          child_.reset();
          FAIL() << "Child exited before " << label
                 << " (si_code=" << info->si_code << ", si_status="
                 << info->si_status  // NOLINT(misc-include-cleaner)
                 << "). Output:\n"
                 << output_;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    FAIL() << "Timed out waiting for " << label << ". Output:\n" << output_;
  }

  void WaitUntilRunning() {
    WaitWhileDraining(
        [this](absl::string_view output) {
          const Result<cvd::InstanceState> state = StoredState();
          return absl::StrContains(output, kXtermUseAlternateScreen) &&
                 state.has_value() && *state == cvd::INSTANCE_STATE_RUNNING;
        },
        "RUNNING + alternate screen");
  }

  void WaitForFile(const std::string& path) {
    WaitWhileDraining([&path](absl::string_view) { return FileExists(path); },
                      path);
  }

  void SendSigint() {
    ASSERT_TRUE(child_.has_value());
    CF_ASSERT(child_->SendSignalToGroup(SIGINT));
  }

  void ExpectStoppedCleanly(bool check_alt_screen = true) {
    ASSERT_TRUE(child_.has_value()) << "Child already exited. Output:\n"
                                    << output_;
    // NOLINTNEXTLINE(misc-include-cleaner): siginfo_t
    siginfo_t info = {};
    ASSERT_NO_FATAL_FAILURE(WaitWhileDraining(
        [this, &info](absl::string_view) {
          // NOLINTNEXTLINE(misc-include-cleaner): WEXITED
          const Result<siginfo_t> res = child_->Wait(WNOHANG | WEXITED);
          if (!res.has_value() || res->si_pid == 0) {
            return false;
          }
          info = *res;
          return true;
        },
        "child exit", /*fail_on_exit=*/false));
    child_.reset();
    DrainPty();
    // NOLINTNEXTLINE(misc-include-cleaner): CLD_EXITED
    ASSERT_EQ(info.si_code, CLD_EXITED)
        << "Child died from signal " << info.si_status << ". Output:\n"
        << output_;
    EXPECT_EQ(info.si_status, 0) << "Output:\n" << output_;
    EXPECT_TRUE(FileExists(Path("stop_completed")));
    EXPECT_THAT(StoredState(), IsOkAndValue(cvd::INSTANCE_STATE_STOPPED));
    EXPECT_THAT(output_, HasSubstr("Device stopped."));
    if (check_alt_screen) {
      EXPECT_THAT(output_, HasSubstr(kXtermUseMainScreen));
    }
  }

  TemporaryDir temp_dir_;
  Fd pty_fd_;
  std::optional<Subprocess> child_;
  std::string output_;
};

// Re-exec'd child entrypoint invoked from <tmp>/cuttlefish-common/bin/cvd.
TEST(CvdStartInterruptChild, DISABLED_Entrypoint) {
  absl::SetStderrThreshold(absl::LogSeverityAtLeast::kInfo);
  const char* root_env = getenv(kChildRootEnv);
  ASSERT_NE(root_env, nullptr);
  const std::string root(root_env);
  const std::string slot_dir = absl::StrCat(root, "/slot");

  InstanceLockFileManager lock_manager(absl::StrCat(root, "/locks/"));
  InstanceDatabase instance_db(absl::StrCat(root, "/instance_database.binpb"));
  InstanceManager manager(&lock_manager, instance_db,
                          absl::StrCat(root, "/per_user"));

  const std::unordered_map<std::string, std::string> env = {
      {"HOME", slot_dir},
      {"ANDROID_HOST_OUT", slot_dir},
      {"ANDROID_PRODUCT_OUT", slot_dir},
      {"PATH", "/usr/bin:/bin"},
      {"TERM", "xterm-256color"},
  };
  CommandRequest request = CF_ASSERT(
      CommandRequestBuilder()
          .SetEnv(env)
          .AddArguments({"cvd", "start", "--daemon=false"})
          .SetSelectorOptions(selector::SelectorOptions{.group_name = "cvd_1"})
          .Build());

  CvdStartCommandHandler handler(manager);
  CF_ASSERT(handler.Handle(request));
}

TEST_F(CvdStartInterruptTest, DoubleCtrlCDuringShutdownRecordsStopped) {
  SpawnChild();
  WaitUntilRunning();

  SendSigint();
  WaitForFile(Path("stop_started"));

  SendSigint();
  WaitWhileDraining(
      [](absl::string_view output) {
        return absl::StrContains(output,
                                 "Already stopping device, please wait...");
      },
      "already stopping message");
  CF_ASSERT(WriteNewFile(Path("stop_release"), "go"));

  ExpectStoppedCleanly();
}

TEST_F(CvdStartInterruptTest, RapidCtrlCBurstBeforeStopStartsRecordsStopped) {
  SpawnChild();
  WaitUntilRunning();

  for (int i = 0; i < 5; ++i) {
    SendSigint();
    std::this_thread::yield();
  }
  WaitForFile(Path("stop_started"));
  CF_ASSERT(WriteNewFile(Path("stop_release"), "go"));

  // Rapid SIGINTs can interrupt MonitorLogs' std::cout flush with EINTR.
  ExpectStoppedCleanly(/*check_alt_screen=*/false);
}

TEST_F(CvdStartInterruptTest,
       SingleCtrlCDuringBootCompleteMetricsStopsCleanly) {
  // Succeed on GatherVmStartMetrics (1st call), then pause inside
  // GatherVmBootCompleteMetrics (2nd call) so SIGINT arrives mid-metrics.
  // Use shell redirection (no child fork and no trap) so SIGINT stays SIG_DFL.
  const std::string transmitter = absl::StrCat(
      "#!/bin/sh\nif [ ! -f '", Path("metrics_called"), "' ]; then : > '",
      Path("metrics_called"), "'; exit 0; fi\n: > '", Path("metrics_started"),
      "'\nexec sleep 30\n");
  CF_ASSERT(WriteNewFile(Path("metrics_transmitter"), transmitter, 0755));

  SpawnChild();
  WaitForFile(Path("metrics_started"));

  SendSigint();
  WaitForFile(Path("stop_started"));

  SendSigint();
  WaitWhileDraining(
      [](absl::string_view output) {
        return absl::StrContains(output,
                                 "Already stopping device, please wait...");
      },
      "already stopping message");
  CF_ASSERT(WriteNewFile(Path("stop_release"), "go"));

  ExpectStoppedCleanly();
}

}  // namespace
}  // namespace cuttlefish
