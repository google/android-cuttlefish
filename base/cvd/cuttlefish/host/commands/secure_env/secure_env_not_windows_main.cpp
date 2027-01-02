//
// Copyright (C) 2020 The Android Open Source Project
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

#include <gflags/gflags.h>
#include <keymaster/android_keymaster.h>
#include <keymaster/contexts/pure_soft_keymaster_context.h>
#include <keymaster/soft_keymaster_logger.h>
#include <termios.h>
#include <tss2/tss2_esys.h>
#include <tss2/tss2_rc.h>
#include <unistd.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/globals.h"
#include "absl/log/initialize.h"
#include "absl/log/log.h"

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/common/libs/security/gatekeeper_channel_sharedfd.h"
#include "cuttlefish/common/libs/security/keymaster_channel_sharedfd.h"
#include "cuttlefish/common/libs/transport/channel_sharedfd.h"
#include "cuttlefish/host/commands/kernel_log_monitor/kernel_log_server.h"
#include "cuttlefish/host/commands/kernel_log_monitor/utils.h"
#include "cuttlefish/host/commands/secure_env/device_tpm.h"
#include "cuttlefish/host/commands/secure_env/gatekeeper_responder.h"
#include "cuttlefish/host/commands/secure_env/in_process_tpm.h"
#include "cuttlefish/host/commands/secure_env/jcardsim_interface.h"
#include "cuttlefish/host/commands/secure_env/jcardsim_responder.h"
#include "cuttlefish/host/commands/secure_env/keymaster_responder.h"
#include "cuttlefish/host/commands/secure_env/oemlock/oemlock.h"
#include "cuttlefish/host/commands/secure_env/oemlock/oemlock_responder.h"
#include "cuttlefish/host/commands/secure_env/proxy_keymaster_context.h"
#include "cuttlefish/host/commands/secure_env/rust/kmr_ta.h"
#include "cuttlefish/host/commands/secure_env/soft_gatekeeper.h"
#include "cuttlefish/host/commands/secure_env/storage/insecure_json_storage.h"
#include "cuttlefish/host/commands/secure_env/storage/storage.h"
#include "cuttlefish/host/commands/secure_env/storage/tpm_storage.h"
#include "cuttlefish/host/commands/secure_env/suspend_resume_handler.h"
#include "cuttlefish/host/commands/secure_env/tpm_gatekeeper.h"
#include "cuttlefish/host/commands/secure_env/tpm_keymaster_context.h"
#include "cuttlefish/host/commands/secure_env/tpm_keymaster_enforcement.h"
#include "cuttlefish/host/commands/secure_env/tpm_resource_manager.h"
#include "cuttlefish/host/commands/secure_env/weaver/weaver_ta.h"
#include "cuttlefish/host/commands/secure_env/worker_thread_loop_body.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/config/logging.h"

DEFINE_int32(confui_server_fd, -1,
             "UNUSED - Kept because run_cvd still passes it to support older "
             "secure_env binaries");
DEFINE_int32(snapshot_control_fd, -1,
             "A socket connected to run_cvd for snapshot operations and"
             "responses");
DEFINE_int32(keymaster_fd_in, -1, "A pipe for keymaster communication");
DEFINE_int32(keymaster_fd_out, -1, "A pipe for keymaster communication");
DEFINE_int32(keymint_fd_in, -1, "A pipe for keymint communication");
DEFINE_int32(keymint_fd_out, -1, "A pipe for keymint communication");
DEFINE_int32(gatekeeper_fd_in, -1, "A pipe for gatekeeper communication");
DEFINE_int32(gatekeeper_fd_out, -1, "A pipe for gatekeeper communication");
DEFINE_int32(oemlock_fd_in, -1, "A pipe for oemlock communication");
DEFINE_int32(oemlock_fd_out, -1, "A pipe for oemlock communication");
#ifndef CUTTLEFISH_DISABLE_WEAVER
DEFINE_int32(weaver_fd_in, -1, "A pipe for weaver communication");
DEFINE_int32(weaver_fd_out, -1, "A pipe for weaver communication");
DEFINE_string(weaver_storage_path, "", "Path to weaver storage file");
constexpr bool kEnableWeaver = true;
#else
constexpr int FLAGS_weaver_fd_in = -1;
constexpr int FLAGS_weaver_fd_out = -1;
constexpr const char* FLAGS_weaver_storage_path = "";
constexpr bool kEnableWeaver = false;
#endif
DEFINE_int32(kernel_events_fd, -1,
             "A pipe for monitoring events based on "
             "messages written to the kernel log. This "
             "is used by secure_env to monitor for "
             "device reboots.");

DEFINE_string(tpm_impl, "in_memory",
              "The TPM implementation. \"in_memory\" or \"host_device\"");

DEFINE_string(keymint_impl, "tpm",
              "The KeyMint implementation. \"tpm\" or \"software\"");

DEFINE_string(gatekeeper_impl, "tpm",
              "The gatekeeper implementation. \"tpm\" or \"software\"");

DEFINE_string(oemlock_impl, "tpm",
              "The oemlock implementation. \"tpm\" or \"software\"");

DEFINE_int32(jcardsim_fd_in, -1, "A pipe for jcardsim communication");
DEFINE_int32(jcardsim_fd_out, -1, "A pipe for jcardsim communication");
DEFINE_bool(enable_jcard_simulator, false, "Whether to enable jcardsimulator.");
DEFINE_int32(
    ready_fd, -1,
    "Optional file descriptor to signal readiness once workers start.");

namespace cuttlefish {
namespace {

// Copied from AndroidKeymaster4Device
constexpr size_t kOperationTableSize = 16;
constexpr std::chrono::seconds kRestartLockTimeout(2);

void ConfigureRawIfTty(int fd) {
  if (isatty(fd)) {
    struct termios tty;
    if (tcgetattr(fd, &tty) == 0) {
      cfmakeraw(&tty);
      tcsetattr(fd, TCSANOW, &tty);
    }
  }
}

// Dup a command line file descriptor into a SharedFD.
SharedFD DupFdFlag(gflags::int32 fd) {
  CHECK(fd != -1);
  ConfigureRawIfTty(fd);
  SharedFD duped = SharedFD::Dup(fd);
  CHECK(duped->IsOpen()) << "Could not dup output fd: " << duped->StrError();
  // The original FD is intentionally kept open so that we can re-exec this
  // process without having to do a bunch of argv book-keeping.
  return duped;
}

// Re-launch this process with all the same flags it was originallys started
// with.
[[noreturn]] void ReExecSelf() {
  // Allocate +1 entry for terminating nullptr.
  std::vector<char*> argv(gflags::GetArgvs().size() + 1, nullptr);
  for (size_t i = 0; i < gflags::GetArgvs().size(); ++i) {
    argv[i] = strdup(gflags::GetArgvs()[i].c_str());
    CHECK(argv[i] != nullptr) << "OOM";
  }
  execv(SecureEnvBinary().c_str(), argv.data());
  char buf[128];
  LOG(FATAL) << "Exec failed, secure_env is out of sync with the guest: "
             << errno << "(" << strerror_r(errno, buf, sizeof(buf)) << ")";
  abort();  // LOG(FATAL) isn't marked as noreturn
}

// Spin up a thread that monitors for a kernel loaded event, then re-execs
// this process. This way, secure_env's boot tracking matches up with the guest.
std::thread StartKernelEventMonitor(SharedFD kernel_events_fd,
                                    std::timed_mutex& oemlock_lock) {
  return std::thread([kernel_events_fd, &oemlock_lock]() {
    while (kernel_events_fd->IsOpen()) {
      auto read_result = monitor::ReadEvent(kernel_events_fd);
      CHECK(read_result.has_value()) << read_result.error();
      CHECK(read_result->has_value()) << "EOF in kernel log monitor";
      if ((*read_result)->event == monitor::Event::BootloaderLoaded) {
        VLOG(0) << "secure_env detected guest reboot, restarting.";

        // secure_env app potentially may become stuck at IO during holding the
        // lock, so limit the waiting time to make sure self-restart is executed
        // as expected
        const bool locked = oemlock_lock.try_lock_for(kRestartLockTimeout);
        if (!locked) {
          LOG(WARNING) << "Couldn't acquire oemlock lock within timeout. "
                          "Executing self-restart anyway";
        }

        ReExecSelf();

        if (locked) {
          oemlock_lock.unlock();
        }
      }
    }
  });
}

using EsysContextPtr = std::unique_ptr<ESYS_CONTEXT, void (*)(ESYS_CONTEXT*)>;

struct GatekeeperComponents {
  // Declared before `gatekeeper` and `keymaster_enforcement` so storage
  // outlives the objects holding references to it.
  std::unique_ptr<secure_env::TpmStorage> secure_storage;
  std::unique_ptr<secure_env::InsecureJsonStorage> insecure_storage;
  std::unique_ptr<gatekeeper::GateKeeper> gatekeeper;
  std::unique_ptr<keymaster::KeymasterEnforcement> keymaster_enforcement;
};

struct OemLockComponents {
  // Declared before `oemlock` so `storage` outlives `oemlock`.
  std::unique_ptr<secure_env::Storage> storage;
  std::unique_ptr<oemlock::OemLock> oemlock;
};

Result<std::unique_ptr<Tpm>> CreateTpm(const std::string& tpm_impl) {
  if (tpm_impl == "in_memory") {
    return std::make_unique<InProcessTpm>();
  } else if (tpm_impl == "host_device") {
    return std::make_unique<DeviceTpm>("/dev/tpm0");
  }
  return CF_ERR("Unknown TPM implementation: " << tpm_impl);
}

Result<EsysContextPtr> CreateEsysContext(Tpm& tpm) {
  TSS2_TCTI_CONTEXT* const tcti_context = tpm.TctiContext();
  CF_EXPECT(tcti_context != nullptr,
            "Unable to connect to TPM implementation.");
  ESYS_CONTEXT* esys_ptr = nullptr;
  const TSS2_RC rc = Esys_Initialize(&esys_ptr, tcti_context, nullptr);
  CF_EXPECTF(rc == TPM2_RC_SUCCESS, "Could not initialize esys: {} ({})",
             Tss2_RC_Decode(rc), rc);
  return EsysContextPtr(esys_ptr,
                        [](ESYS_CONTEXT* esys) { Esys_Finalize(&esys); });
}

Result<GatekeeperComponents> CreateGatekeeperComponents(
    const std::string& gatekeeper_impl, TpmResourceManager& resource_manager) {
  GatekeeperComponents components;
  if (gatekeeper_impl == "software") {
    components.gatekeeper = std::make_unique<gatekeeper::SoftGateKeeper>();
    components.keymaster_enforcement =
        std::make_unique<keymaster::SoftKeymasterEnforcement>(64, 64);
    return components;
  } else if (gatekeeper_impl == "tpm") {
    components.secure_storage = std::make_unique<secure_env::TpmStorage>(
        resource_manager, "gatekeeper_secure");
    components.insecure_storage =
        std::make_unique<secure_env::InsecureJsonStorage>(
            "gatekeeper_insecure");
    std::unique_ptr<TpmGatekeeper> tpm_gatekeeper =
        std::make_unique<TpmGatekeeper>(resource_manager,
                                        *components.secure_storage,
                                        *components.insecure_storage);
    components.keymaster_enforcement =
        std::make_unique<TpmKeymasterEnforcement>(resource_manager,
                                                  *tpm_gatekeeper);
    components.gatekeeper = std::move(tpm_gatekeeper);
    return components;
  }
  return CF_ERR("Invalid gatekeeper implementation: " << gatekeeper_impl);
}

Result<OemLockComponents> CreateOemLockComponents(
    const std::string& oemlock_impl, TpmResourceManager& resource_manager) {
  OemLockComponents components;
  if (oemlock_impl == "software") {
    components.storage =
        std::make_unique<secure_env::InsecureJsonStorage>("oemlock_insecure");
  } else if (oemlock_impl == "tpm") {
    components.storage = std::make_unique<secure_env::TpmStorage>(
        resource_manager, "oemlock_secure");
  } else {
    return CF_ERR("Invalid oemlock implementation: " << oemlock_impl);
  }
  components.oemlock = std::make_unique<oemlock::OemLock>(*components.storage);
  return components;
}

}  // namespace

Result<void> SecureEnvMain(int argc, char** argv) {
  if (CuttlefishConfig::Get() != nullptr) {
    DefaultSubprocessLogging(argv);
  } else {
    absl::InitializeLog();
    absl::SetStderrThreshold(absl::LogSeverityAtLeast::kInfo);
  }
  gflags::ParseCommandLineFlags(&argc, &argv, true);
  keymaster::SoftKeymasterLogger km_logger;

  const std::unique_ptr<Tpm> tpm = CF_EXPECT(CreateTpm(FLAGS_tpm_impl));
  const EsysContextPtr esys = CF_EXPECT(CreateEsysContext(*tpm));
  TpmResourceManager resource_manager(esys.get());
  const GatekeeperComponents gatekeeper_components = CF_EXPECT(
      CreateGatekeeperComponents(FLAGS_gatekeeper_impl, resource_manager));
  const OemLockComponents oemlock_components =
      CF_EXPECT(CreateOemLockComponents(FLAGS_oemlock_impl, resource_manager));
  gatekeeper::GateKeeper* const gatekeeper =
      gatekeeper_components.gatekeeper.get();
  oemlock::OemLock* const oemlock = oemlock_components.oemlock.get();
  keymaster::KeymasterEnforcement* const keymaster_enforcement =
      gatekeeper_components.keymaster_enforcement.get();
  std::unique_ptr<JCardSimInterface> jcs_interface = nullptr;
  bool enable_jcard_simulator = FLAGS_enable_jcard_simulator;
  if (enable_jcard_simulator) {
    jcs_interface = CF_EXPECT(JCardSimInterface::Create(),
                              "Failed to initialize JCardSimulator");
  }
  std::unique_ptr<keymaster::KeymasterContext> keymaster_context;
  std::unique_ptr<keymaster::AndroidKeymaster> keymaster;
  std::timed_mutex oemlock_lock;
  std::vector<std::thread> threads;

  int security_level;
  if (FLAGS_keymint_impl == "software") {
    security_level = KM_SECURITY_LEVEL_SOFTWARE;
  } else if (FLAGS_keymint_impl == "tpm") {
    security_level = KM_SECURITY_LEVEL_TRUSTED_ENVIRONMENT;
  } else {
    return CF_ERR("Unknown Keymint Implementation: " + FLAGS_keymint_impl);
  }

  // go/cf-secure-env-snapshot
  auto [rust_snapshot_socket1, rust_snapshot_socket2] =
      std::pair<SharedFD, SharedFD>(
          CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0)));
  auto [keymaster_snapshot_socket1, keymaster_snapshot_socket2] =
      std::pair<SharedFD, SharedFD>(
          CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0)));
  auto [gatekeeper_snapshot_socket1, gatekeeper_snapshot_socket2] =
      std::pair<SharedFD, SharedFD>(
          CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0)));
  auto [oemlock_snapshot_socket1, oemlock_snapshot_socket2] =
      std::pair<SharedFD, SharedFD>(
          CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0)));
  std::optional<SharedFD> weaver_snapshot_socket1 = std::nullopt;
  std::optional<SharedFD> weaver_snapshot_socket2 = std::nullopt;
  if (kEnableWeaver) {
    std::tie(weaver_snapshot_socket1, weaver_snapshot_socket2) =
        CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0));
  }
  // jcardsim snapshot
  std::optional<SharedFD> jcardsim_snapshot_socket1 = std::nullopt;
  std::optional<SharedFD> jcardsim_snapshot_socket2 = std::nullopt;
  if (enable_jcard_simulator) {
    std::tie(jcardsim_snapshot_socket1, jcardsim_snapshot_socket2) =
        CF_EXPECT(Fd::SocketPair(AF_UNIX, SOCK_STREAM, 0));
  }
  std::unique_ptr<SnapshotCommandHandler> suspend_resume_handler;
  if (FLAGS_snapshot_control_fd != -1) {
    SharedFD channel_to_run_cvd = DupFdFlag(FLAGS_snapshot_control_fd);
    suspend_resume_handler = std::make_unique<SnapshotCommandHandler>(
        channel_to_run_cvd,
        SnapshotCommandHandler::SnapshotSockets{
            .rust = std::move(rust_snapshot_socket1),
            .keymaster = std::move(keymaster_snapshot_socket1),
            .gatekeeper = std::move(gatekeeper_snapshot_socket1),
            .oemlock = std::move(oemlock_snapshot_socket1),
            .jcardsim = std::move(jcardsim_snapshot_socket1),
            .weaver = std::move(weaver_snapshot_socket1),
        });
  }

  // The guest image may have either the C++ implementation of
  // KeyMint/Keymaster, xor the Rust implementation of KeyMint.  Those different
  // implementations each need to have a matching TA implementation in
  // secure_env, but they use distincts ports (/dev/hvc3 for C++, /dev/hvc11 for
  // Rust) so start threads for *both* TA implementations -- only one of them
  // will receive any traffic from the guest.

  // Start the Rust reference implementation of KeyMint.
  LOG(INFO) << "starting Rust KeyMint TA implementation in a thread";

  int keymint_in = FLAGS_keymint_fd_in;
  int keymint_out = FLAGS_keymint_fd_out;
  ConfigureRawIfTty(keymint_in);
  ConfigureRawIfTty(keymint_out);
  TpmResourceManager* const rm = &resource_manager;
  threads.emplace_back([rm, keymint_in, keymint_out, security_level,
                        rust_snapshot_socket2 =
                            std::move(rust_snapshot_socket2)]() {
    int snapshot_socket_fd = std::move(rust_snapshot_socket2)->UNMANAGED_Dup();
    kmr_ta_main(keymint_in, keymint_out, security_level, rm,
                snapshot_socket_fd);
  });

  // Start the C++ reference implementation of KeyMint.
  LOG(INFO) << "starting C++ KeyMint implementation in a thread with FDs in="
            << FLAGS_keymaster_fd_in << ", out=" << FLAGS_keymaster_fd_out;
  CF_EXPECTF(security_level == KM_SECURITY_LEVEL_SOFTWARE ||
                 security_level == KM_SECURITY_LEVEL_TRUSTED_ENVIRONMENT,
             "Unknown keymaster security_level \"{}\" for \"{}\"",
             security_level, FLAGS_keymint_impl);
  if (security_level == KM_SECURITY_LEVEL_SOFTWARE) {
    keymaster_context.reset(new keymaster::PureSoftKeymasterContext(
        keymaster::KmVersion::KEYMINT_3, KM_SECURITY_LEVEL_SOFTWARE));
  } else /* KM_SECURITY_LEVEL_TRUSTED_ENVIRONMENT */ {
    keymaster_context.reset(
        new TpmKeymasterContext(resource_manager, *keymaster_enforcement));
  }

  // keymaster::AndroidKeymaster puts the context pointer into a UniquePtr,
  // taking ownership.
  keymaster.reset(new keymaster::AndroidKeymaster(
      new ProxyKeymasterContext(*keymaster_context), kOperationTableSize,
      keymaster::MessageVersion(keymaster::KmVersion::KEYMINT_3,
                                0 /* km_date */)));

  auto keymaster_in = DupFdFlag(FLAGS_keymaster_fd_in);
  auto keymaster_out = DupFdFlag(FLAGS_keymaster_fd_out);
  keymaster::AndroidKeymaster* borrowed_km = keymaster.get();
  threads.emplace_back([keymaster_in, keymaster_out, borrowed_km,
                        keymaster_snapshot_socket2 =
                            std::move(keymaster_snapshot_socket2)]() {
    while (true) {
      SharedFdKeymasterChannel keymaster_channel(keymaster_in, keymaster_out);

      KeymasterResponder keymaster_responder(keymaster_channel, *borrowed_km);

      std::function<bool()> keymaster_process_cb = [&keymaster_responder]() {
        return keymaster_responder.ProcessMessage();
      };

      // infinite loop that returns if resetting responder is needed
      auto result = secure_env_impl::WorkerInnerLoop(
          keymaster_process_cb, keymaster_in, keymaster_snapshot_socket2);
      if (!result.has_value()) {
        LOG(FATAL) << "keymaster worker failed: " << result.error();
      }
    }
  });

  auto gatekeeper_in = DupFdFlag(FLAGS_gatekeeper_fd_in);
  auto gatekeeper_out = DupFdFlag(FLAGS_gatekeeper_fd_out);
  threads.emplace_back([gatekeeper_in, gatekeeper_out, &gatekeeper,
                        gatekeeper_snapshot_socket2 =
                            std::move(gatekeeper_snapshot_socket2)]() {
    while (true) {
      SharedFdGatekeeperChannel gatekeeper_channel(gatekeeper_in,
                                                   gatekeeper_out);

      GatekeeperResponder gatekeeper_responder(gatekeeper_channel, *gatekeeper);

      std::function<bool()> gatekeeper_process_cb = [&gatekeeper_responder]() {
        return gatekeeper_responder.ProcessMessage();
      };

      // infinite loop that returns if resetting responder is needed
      auto result = secure_env_impl::WorkerInnerLoop(
          gatekeeper_process_cb, gatekeeper_in, gatekeeper_snapshot_socket2);
      if (!result.has_value()) {
        LOG(FATAL) << "gatekeeper worker failed: " << result.error();
      }
    }
  });

  auto oemlock_in = DupFdFlag(FLAGS_oemlock_fd_in);
  auto oemlock_out = DupFdFlag(FLAGS_oemlock_fd_out);
  threads.emplace_back(
      [oemlock_in, oemlock_out, &oemlock, &oemlock_lock,
       oemlock_snapshot_socket2 = std::move(oemlock_snapshot_socket2)]() {
        while (true) {
          transport::SharedFdChannel channel(oemlock_in, oemlock_out);
          oemlock::OemLockResponder responder(channel, *oemlock, oemlock_lock);

          std::function<bool()> oemlock_process_cb = [&responder]() -> bool {
            return (responder.ProcessMessage().has_value());
          };

          // infinite loop that returns if resetting responder is needed
          auto result = secure_env_impl::WorkerInnerLoop(
              oemlock_process_cb, oemlock_in, oemlock_snapshot_socket2);
          if (!result.has_value()) {
            LOG(FATAL) << "oemlock worker failed: " << result.error();
          }
        }
      });
  if (enable_jcard_simulator) {
    auto jcardsim_in = DupFdFlag(FLAGS_jcardsim_fd_in);
    auto jcardsim_out = DupFdFlag(FLAGS_jcardsim_fd_out);
    threads.emplace_back([jcardsim_in, jcardsim_out,
                          jcs_interface = std::move(jcs_interface),
                          jcardsim_snapshot_socket2 =
                              std::move(jcardsim_snapshot_socket2.value())]() {
      while (true) {
        SharedFdChannel jcardsim_channel(jcardsim_in, jcardsim_out);

        JcardSimResponder jcardsim_responder(jcardsim_channel,
                                             *jcs_interface.get());

        std::function<bool()> jcardsim_process_cb = [&jcardsim_responder]() {
          return (jcardsim_responder.ProcessMessage().has_value());
        };

        // infinite loop that returns if resetting responder is needed
        auto result = secure_env_impl::WorkerInnerLoop(
            jcardsim_process_cb, jcardsim_in, jcardsim_snapshot_socket2);
        if (!result.has_value()) {
          LOG(FATAL) << "jcardsim worker failed: " << result.error();
        }
      }
    });
  }

  if (FLAGS_kernel_events_fd != -1) {
    auto kernel_events_fd = DupFdFlag(FLAGS_kernel_events_fd);
    threads.emplace_back(
        StartKernelEventMonitor(kernel_events_fd, oemlock_lock));
  }

  if (kEnableWeaver) {
    LOG(INFO) << "starting Weaver TA implementation in a thread";
    int weaver_in = FLAGS_weaver_fd_in;
    int weaver_out = FLAGS_weaver_fd_out;
    std::string weaver_storage_path = FLAGS_weaver_storage_path;
    threads.emplace_back(
        [weaver_in, weaver_out,
         weaver_storage_path = std::move(weaver_storage_path),
         weaver_snapshot_socket2 = std::move(*weaver_snapshot_socket2)]() {
          int snapshot_socket_fd =
              std::move(weaver_snapshot_socket2)->UNMANAGED_Dup();
          weaver_ta_main(weaver_in, weaver_out, weaver_storage_path.c_str(),
                         snapshot_socket_fd);
        });
  }

  if (FLAGS_ready_fd != -1) {
    char ready_byte = 'R';
    if (write(FLAGS_ready_fd, &ready_byte, 1) != 1) {
      PLOG(WARNING) << "Failed to write readiness signal to fd "
                    << FLAGS_ready_fd;
    }
  }

  for (auto& t : threads) {
    t.join();
  }
  return {};
}

}  // namespace cuttlefish

int main(int argc, char** argv) {
  auto result = cuttlefish::SecureEnvMain(argc, argv);
  if (result.has_value()) {
    return 0;
  }
  LOG(FATAL) << result.error();
  return -1;
}
