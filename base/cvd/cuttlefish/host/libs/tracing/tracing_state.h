/*
 * Copyright (C) 2026 The Android Open Source Project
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

#pragma once

#include <stdint.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/thread_annotations.h"
#include "absl/synchronization/mutex.h"

#include "cuttlefish/host/libs/tracing/tracing_client.h"

namespace cuttlefish {

// Process-wide tracing client manager paired with lock-free thread_local span
// stacks so tracing never needs pthread_atfork() or a global mutex on the hot
// path.
class TracingState {
 public:
  static TracingState& Get();

  ~TracingState() = default;

  TracingState(const TracingState&) = delete;
  TracingState& operator=(const TracingState&) = delete;

  bool IsEnabled();

  // Explicitly connects (or reconnects) the client to `socket_path` and
  // consumes any CUTTLEFISH_TRACING_PARENT_FLOW_ID from the environment.
  void Connect(const std::string& socket_path) ABSL_LOCKS_EXCLUDED(init_mutex_);

  // Disables further trace emission without destroying previously created
  // clients so concurrent readers remain memory-safe.
  void Disconnect() ABSL_LOCKS_EXCLUDED(init_mutex_);

  void TraceBegin(std::string_view str);
  void TraceEnd();

  // Emits an instant event carrying a new global Perfetto flow ID on the
  // calling thread and returns that ID, or std::nullopt if tracing is disabled.
  std::optional<uint64_t> EmitOutgoingFlow(std::string_view name);

  // Begins a scoped fork trace on the calling thread, emitting an outgoing
  // Perfetto flow event named `name` and returning the parent PID (or 0 if
  // tracing is disabled).
  uint64_t BeginFork(std::string_view name);

  // Ends a scoped fork trace started in `parent_pid`. In the parent process,
  // clears the pending fork flow; in a surviving forked child, ensures
  // inherited spans are re-anchored and the pending fork flow is terminated.
  void EndFork(uint64_t parent_pid);

  // Returns the active client if already initialized without triggering lazy
  // initialization (safe to call from thread_local destructors at exit).
  const TracingClient* GetClientIfInitialized() const;

 private:
  TracingState() = default;

  const TracingClient* GetClient();
  const TracingClient* InitFromEnv() ABSL_LOCKS_EXCLUDED(init_mutex_);
  void ConsumeParentFlowIdFromEnv();

  std::atomic<bool> initialized_{false};
  std::atomic<const TracingClient*> client_{nullptr};
  std::atomic<uint64_t> pending_process_flow_{0};

  absl::Mutex init_mutex_;
  std::vector<std::unique_ptr<TracingClient>> owned_clients_
      ABSL_GUARDED_BY(init_mutex_);
};

}  // namespace cuttlefish
