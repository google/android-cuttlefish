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

#include "cuttlefish/host/libs/tracing/tracing_state.h"

#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/random/random.h"
#include "absl/strings/numbers.h"
#include "absl/synchronization/mutex.h"

#include "cuttlefish/common/libs/utils/environment.h"
#include "cuttlefish/host/libs/tracing/tracing.pb.h"
#include "cuttlefish/host/libs/tracing/tracing_client.h"
#include "cuttlefish/host/libs/tracing/tracing_utils.h"

namespace cuttlefish {
namespace {

uint64_t GetTimestampNs() {
  struct timespec ts{};
#ifdef __linux__
  clock_gettime(CLOCK_BOOTTIME, &ts);  // NOLINT(misc-include-cleaner): <time.h>
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
         static_cast<uint64_t>(ts.tv_nsec);
}

struct PendingForkFlow {
  uint64_t flow_id;
  std::string name;
};

struct ThreadTraceState {
  uint64_t pid = 0;
  uint64_t tid = 0;
  std::string thread_name;
  std::vector<TraceEventProto> trace_stack;
  std::vector<PendingForkFlow> pending_fork_flows;
  std::optional<absl::BitGen> bitgen;

  ~ThreadTraceState() {
    // Only close remaining open spans if we are still in the same process that
    // opened them (e.g. std::exit() in DaemonizeLauncher's foreground parent).
    // Forked children that call exit() (e.g. failed execvp()) have a different
    // PID and must not emit END events for parent spans.
    if (pid == 0 || trace_stack.empty() || pid != GetProcessId()) {
      return;
    }
    const TracingClient* const client =
        TracingState::Get().GetClientIfInitialized();
    if (client == nullptr) {
      return;
    }
    const uint64_t timestamp = GetTimestampNs();
    const std::string_view process_name = GetProcessName();
    for (auto it = trace_stack.rbegin(); it != trace_stack.rend(); ++it) {
      TraceEventProto proto;
      proto.set_type(TRACE_EVENT_TYPE_END);
      proto.set_timestamp(timestamp);
      proto.set_process_id(pid);
      proto.set_process_name(process_name);
      proto.set_thread_id(tid);
      proto.set_thread_name(thread_name);
      client->SendEventProto(proto);
    }
    trace_stack.clear();
  }

  uint64_t NextFlowId() {
    if (!bitgen.has_value()) {
      bitgen.emplace();
    }
    uint64_t id = 0;
    while (id == 0) {
      id = absl::Uniform<uint64_t>(*bitgen);
    }
    return id;
  }

  // Ensures `pid`, `tid`, `thread_name`, and `bitgen` reflect the current
  // process. If this thread survived a fork() without exec(), re-anchors
  // inherited active spans onto the child's track so subsequent TraceEnd()
  // calls remain balanced and terminates the innermost pending fork flow, if
  // any.
  void EnsureCurrent(const TracingClient& client, const uint64_t timestamp) {
    const uint64_t current_pid = GetProcessId();
    if (pid == current_pid) {
      return;
    }
    const bool was_forked = (pid != 0);
    pid = current_pid;
    tid = GetThreadId();
    thread_name = GetCurrentThreadName(tid);
    // Reseed PRNG in the child so flow IDs cannot collide with the parent's.
    bitgen.reset();

    std::optional<PendingForkFlow> pending_fork;
    if (was_forked && !pending_fork_flows.empty()) {
      pending_fork = std::move(pending_fork_flows.back());
    }
    pending_fork_flows.clear();

    if (was_forked) {
      const std::string_view process_name = GetProcessName();
      for (TraceEventProto& event : trace_stack) {
        event.set_timestamp(timestamp);
        event.set_process_id(pid);
        event.set_process_name(process_name);
        event.set_thread_id(tid);
        event.set_thread_name(thread_name);
        event.clear_flow();
        event.clear_terminating_flow();
        client.SendEventProto(event);
      }
      if (pending_fork.has_value()) {
        TraceEventProto proto;
        proto.set_type(TRACE_EVENT_TYPE_INSTANT);
        proto.set_timestamp(timestamp);
        proto.set_process_id(pid);
        proto.set_process_name(process_name);
        proto.set_thread_id(tid);
        proto.set_thread_name(thread_name);
        proto.set_name(pending_fork->name);
        proto.set_flow(pending_fork->flow_id);
        proto.set_terminating_flow(true);
        client.SendEventProto(proto);
      }
    }
  }
};

ThreadTraceState& GetThreadTraceState() {
  thread_local ThreadTraceState state;
  return state;
}

}  // namespace

TracingState& TracingState::Get() {
  static TracingState* const kInstance = new TracingState();
  return *kInstance;
}

bool TracingState::IsEnabled() { return GetClient() != nullptr; }

const TracingClient* TracingState::GetClientIfInitialized() const {
  if (!initialized_.load(std::memory_order_acquire)) {
    return nullptr;
  }
  return client_.load(std::memory_order_acquire);
}

const TracingClient* TracingState::GetClient() {
  if (initialized_.load(std::memory_order_acquire)) {
    return client_.load(std::memory_order_acquire);
  }
  return InitFromEnv();
}

void TracingState::ConsumeParentFlowIdFromEnv() {
  const std::optional<std::string> flow_str =
      StringFromEnv(kTracingParentFlowIdEnv);
  if (!flow_str.has_value()) {
    return;
  }
  uint64_t flow_id = 0;
  if (!flow_str->empty() && absl::SimpleAtoi(*flow_str, &flow_id) &&
      flow_id != 0) {
    pending_process_flow_.store(flow_id, std::memory_order_release);
  }
  unsetenv(kTracingParentFlowIdEnv);
}

const TracingClient* TracingState::InitFromEnv() {
  absl::MutexLock lock(init_mutex_);
  if (initialized_.load(std::memory_order_relaxed)) {
    return client_.load(std::memory_order_relaxed);
  }

  std::unique_ptr<TracingClient> new_client = TracingClient::CreateFromEnv();
  const TracingClient* raw_client = nullptr;
  if (new_client != nullptr) {
    raw_client = new_client.get();
    owned_clients_.push_back(std::move(new_client));
    ConsumeParentFlowIdFromEnv();
  }
  client_.store(raw_client, std::memory_order_release);
  initialized_.store(true, std::memory_order_release);
  return raw_client;
}

void TracingState::Connect(const std::string& socket_path) {
  absl::MutexLock lock(init_mutex_);
  std::unique_ptr<TracingClient> new_client =
      TracingClient::Create(socket_path);
  const TracingClient* raw_client = nullptr;
  if (new_client != nullptr) {
    raw_client = new_client.get();
    owned_clients_.push_back(std::move(new_client));
    ConsumeParentFlowIdFromEnv();
  }
  client_.store(raw_client, std::memory_order_release);
  initialized_.store(true, std::memory_order_release);
}

void TracingState::Disconnect() {
  absl::MutexLock lock(init_mutex_);
  client_.store(nullptr, std::memory_order_release);
  pending_process_flow_.store(0, std::memory_order_release);
  initialized_.store(true, std::memory_order_release);
}

void TracingState::TraceBegin(const std::string_view str) {
  const TracingClient* const client = GetClient();
  if (client == nullptr) {
    return;
  }

  const uint64_t timestamp = GetTimestampNs();
  ThreadTraceState& thread_state = GetThreadTraceState();
  thread_state.EnsureCurrent(*client, timestamp);

  TraceEventProto new_event;
  new_event.set_type(TRACE_EVENT_TYPE_BEGIN);
  new_event.set_timestamp(timestamp);
  new_event.set_process_id(thread_state.pid);
  new_event.set_process_name(GetProcessName());
  new_event.set_thread_id(thread_state.tid);
  new_event.set_thread_name(thread_state.thread_name);
  new_event.set_name(str);

  const uint64_t incoming_flow =
      pending_process_flow_.exchange(0, std::memory_order_acq_rel);
  if (incoming_flow != 0) {
    new_event.set_flow(incoming_flow);
    new_event.set_terminating_flow(true);
  }

  client->SendEventProto(new_event);
  thread_state.trace_stack.push_back(std::move(new_event));
}

void TracingState::TraceEnd() {
  const TracingClient* const client = GetClient();
  if (client == nullptr) {
    return;
  }

  const uint64_t timestamp = GetTimestampNs();
  ThreadTraceState& thread_state = GetThreadTraceState();
  thread_state.EnsureCurrent(*client, timestamp);

  if (thread_state.trace_stack.empty()) {
    LOG(ERROR) << "TraceEnd called with empty trace stack";
    return;
  }

  thread_state.trace_stack.pop_back();

  TraceEventProto proto;
  proto.set_type(TRACE_EVENT_TYPE_END);
  proto.set_timestamp(timestamp);
  proto.set_process_id(thread_state.pid);
  proto.set_process_name(GetProcessName());
  proto.set_thread_id(thread_state.tid);
  proto.set_thread_name(thread_state.thread_name);

  client->SendEventProto(proto);
}

std::optional<uint64_t> TracingState::EmitOutgoingFlow(
    const std::string_view name) {
  const TracingClient* const client = GetClient();
  if (client == nullptr) {
    return std::nullopt;
  }

  const uint64_t timestamp = GetTimestampNs();
  ThreadTraceState& thread_state = GetThreadTraceState();
  thread_state.EnsureCurrent(*client, timestamp);

  const uint64_t flow_id = thread_state.NextFlowId();

  TraceEventProto proto;
  proto.set_type(TRACE_EVENT_TYPE_INSTANT);
  proto.set_timestamp(timestamp);
  proto.set_process_id(thread_state.pid);
  proto.set_process_name(GetProcessName());
  proto.set_thread_id(thread_state.tid);
  proto.set_thread_name(thread_state.thread_name);
  proto.set_name(name);
  proto.set_flow(flow_id);

  client->SendEventProto(proto);
  return flow_id;
}

uint64_t TracingState::BeginFork(const std::string_view name) {
  const std::optional<uint64_t> flow_id = EmitOutgoingFlow(name);
  if (!flow_id.has_value()) {
    return 0;
  }
  ThreadTraceState& thread_state = GetThreadTraceState();
  thread_state.pending_fork_flows.push_back(PendingForkFlow{
      .flow_id = *flow_id,
      .name = std::string(name),
  });
  return thread_state.pid;
}

void TracingState::EndFork(const uint64_t parent_pid) {
  if (parent_pid == 0) {
    return;
  }
  ThreadTraceState& thread_state = GetThreadTraceState();
  if (GetProcessId() == parent_pid) {
    if (!thread_state.pending_fork_flows.empty()) {
      thread_state.pending_fork_flows.pop_back();
    }
    return;
  }
  const TracingClient* const client = GetClient();
  if (client == nullptr) {
    thread_state.pending_fork_flows.clear();
    return;
  }
  thread_state.EnsureCurrent(*client, GetTimestampNs());
}

}  // namespace cuttlefish
