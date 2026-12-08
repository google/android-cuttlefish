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

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/random/distributions.h"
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

class ThreadTraceState {
 public:
  ~ThreadTraceState() {
    // Only close remaining open spans if we are still in the same process that
    // opened them (e.g. std::exit() in DaemonizeLauncher's foreground parent).
    // Forked children that call exit() (e.g. failed execvp()) have a different
    // PID and must not emit END events for parent spans.
    if (pid_ == 0 || trace_stack_.empty() || pid_ != GetProcessId()) {
      return;
    }
    TracingClient* const client = TracingState::Get().GetClientIfInitialized();
    if (client == nullptr) {
      return;
    }
    const uint64_t timestamp = GetTimestampNs();
    const std::string_view process_name = GetProcessName();
    for (size_t i = 0; i < trace_stack_.size(); ++i) {
      TraceEventProto proto;
      proto.set_type(TRACE_EVENT_TYPE_END);
      proto.set_timestamp(timestamp);
      proto.set_process_id(pid_);
      proto.set_process_name(process_name);
      proto.set_thread_id(tid_);
      proto.set_thread_name(thread_name_);
      client->SendEventProto(proto);
    }
    trace_stack_.clear();
  }

  void TraceBegin(TracingClient& client, std::string_view str,
                  std::atomic<uint64_t>& pending_process_flow) {
    const uint64_t timestamp = GetTimestampNs();
    EnsureCurrent(client, timestamp);

    TraceEventProto new_event;
    new_event.set_type(TRACE_EVENT_TYPE_BEGIN);
    new_event.set_timestamp(timestamp);
    new_event.set_process_id(pid_);
    new_event.set_process_name(GetProcessName());
    new_event.set_thread_id(tid_);
    new_event.set_thread_name(thread_name_);
    new_event.set_name(str);

    const uint64_t incoming_flow =
        pending_process_flow.exchange(0, std::memory_order_acq_rel);
    if (incoming_flow != 0) {
      new_event.set_flow(incoming_flow);
      new_event.set_terminating_flow(true);
    }

    client.SendEventProto(new_event);
    trace_stack_.push_back(std::move(new_event));
  }

  void TraceEnd(TracingClient& client) {
    const uint64_t timestamp = GetTimestampNs();
    EnsureCurrent(client, timestamp);

    if (trace_stack_.empty()) {
      LOG(ERROR) << "TraceEnd called with empty trace stack";
      return;
    }

    trace_stack_.pop_back();

    TraceEventProto proto;
    proto.set_type(TRACE_EVENT_TYPE_END);
    proto.set_timestamp(timestamp);
    proto.set_process_id(pid_);
    proto.set_process_name(GetProcessName());
    proto.set_thread_id(tid_);
    proto.set_thread_name(thread_name_);

    client.SendEventProto(proto);
  }

  uint64_t EmitOutgoingFlow(TracingClient& client, std::string_view name) {
    const uint64_t timestamp = GetTimestampNs();
    EnsureCurrent(client, timestamp);

    const uint64_t flow_id = NextFlowId();

    TraceEventProto proto;
    proto.set_type(TRACE_EVENT_TYPE_INSTANT);
    proto.set_timestamp(timestamp);
    proto.set_process_id(pid_);
    proto.set_process_name(GetProcessName());
    proto.set_thread_id(tid_);
    proto.set_thread_name(thread_name_);
    proto.set_name(name);
    proto.set_flow(flow_id);

    client.SendEventProto(proto);
    return flow_id;
  }

  uint64_t BeginFork(TracingClient& client, std::string_view name) {
    const uint64_t flow_id = EmitOutgoingFlow(client, name);
    pending_fork_flows_.push_back(PendingForkFlow{
        .flow_id = flow_id,
        .name = std::string(name),
    });
    return pid_;
  }

  void PopPendingForkFlow() {
    if (!pending_fork_flows_.empty()) {
      pending_fork_flows_.pop_back();
    }
  }

  void EndForkInChild(TracingClient* client) {
    if (client == nullptr) {
      pending_fork_flows_.clear();
      return;
    }
    EnsureCurrent(*client, GetTimestampNs());
  }

 private:
  uint64_t NextFlowId() {
    if (!bitgen_.has_value()) {
      bitgen_.emplace();
    }
    return absl::Uniform<uint64_t>(absl::IntervalClosedClosed, *bitgen_, 1,
                                   std::numeric_limits<uint64_t>::max());
  }

  // Ensures `pid_`, `tid_`, `thread_name_`, and `bitgen_` reflect the current
  // process. If this thread survived a fork() without exec(), re-anchors
  // inherited active spans onto the child's track so subsequent TraceEnd()
  // calls remain balanced and terminates the innermost pending fork flow, if
  // any.
  void EnsureCurrent(TracingClient& client, uint64_t timestamp) {
    const uint64_t current_pid = GetProcessId();
    if (pid_ == current_pid) {
      return;
    }
    const bool was_forked = (pid_ != 0);
    pid_ = current_pid;
    tid_ = GetThreadId();
    thread_name_ = GetCurrentThreadName(tid_);
    // Reseed PRNG in the child so flow IDs cannot collide with the parent's.
    bitgen_.reset();

    std::optional<PendingForkFlow> pending_fork;
    if (was_forked && !pending_fork_flows_.empty()) {
      pending_fork = std::move(pending_fork_flows_.back());
    }
    pending_fork_flows_.clear();

    if (was_forked) {
      const std::string_view process_name = GetProcessName();
      for (TraceEventProto& event : trace_stack_) {
        event.set_timestamp(timestamp);
        event.set_process_id(pid_);
        event.set_process_name(process_name);
        event.set_thread_id(tid_);
        event.set_thread_name(thread_name_);
        event.clear_flow();
        event.clear_terminating_flow();
        client.SendEventProto(event);
      }
      if (pending_fork.has_value()) {
        TraceEventProto proto;
        proto.set_type(TRACE_EVENT_TYPE_INSTANT);
        proto.set_timestamp(timestamp);
        proto.set_process_id(pid_);
        proto.set_process_name(process_name);
        proto.set_thread_id(tid_);
        proto.set_thread_name(thread_name_);
        proto.set_name(pending_fork->name);
        proto.set_flow(pending_fork->flow_id);
        proto.set_terminating_flow(true);
        client.SendEventProto(proto);
      }
    }
  }

  uint64_t pid_ = 0;
  uint64_t tid_ = 0;
  std::string thread_name_;
  std::vector<TraceEventProto> trace_stack_;
  std::vector<PendingForkFlow> pending_fork_flows_;
  std::optional<absl::BitGen> bitgen_;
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

TracingClient* TracingState::GetClientIfInitialized() const {
  return client_.load(std::memory_order_acquire);
}

TracingClient* TracingState::GetClient() {
  std::call_once(init_once_, [this]() { InitFromEnv(); });
  return client_.load(std::memory_order_acquire);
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

void TracingState::InitFromEnv() {
  absl::MutexLock lock(init_mutex_);
  owned_client_ = TracingClient::CreateFromEnv();
  if (owned_client_ != nullptr) {
    ConsumeParentFlowIdFromEnv();
  }
  client_.store(owned_client_.get(), std::memory_order_release);
}

void TracingState::Connect(const std::string& socket_path) {
  std::call_once(init_once_, []() {});
  absl::MutexLock lock(init_mutex_);
  CHECK(owned_client_ == nullptr) << "TracingState is already connected.";
  owned_client_ = TracingClient::Create(socket_path);
  if (owned_client_ != nullptr) {
    ConsumeParentFlowIdFromEnv();
  }
  client_.store(owned_client_.get(), std::memory_order_release);
}

void TracingState::Disconnect() {
  std::call_once(init_once_, []() {});
  absl::MutexLock lock(init_mutex_);
  client_.store(nullptr, std::memory_order_release);
  pending_process_flow_.store(0, std::memory_order_release);
}

void TracingState::TraceBegin(const std::string_view str) {
  TracingClient* const client = GetClient();
  if (client == nullptr) {
    return;
  }
  GetThreadTraceState().TraceBegin(*client, str, pending_process_flow_);
}

void TracingState::TraceEnd() {
  TracingClient* const client = GetClient();
  if (client == nullptr) {
    return;
  }
  GetThreadTraceState().TraceEnd(*client);
}

std::optional<uint64_t> TracingState::EmitOutgoingFlow(
    const std::string_view name) {
  TracingClient* const client = GetClient();
  if (client == nullptr) {
    return std::nullopt;
  }
  return GetThreadTraceState().EmitOutgoingFlow(*client, name);
}

uint64_t TracingState::BeginFork(const std::string_view name) {
  TracingClient* const client = GetClient();
  if (client == nullptr) {
    return 0;
  }
  return GetThreadTraceState().BeginFork(*client, name);
}

void TracingState::EndFork(const uint64_t parent_pid) {
  if (parent_pid == 0) {
    return;
  }
  ThreadTraceState& thread_state = GetThreadTraceState();
  if (GetProcessId() == parent_pid) {
    thread_state.PopPendingForkFlow();
    return;
  }
  thread_state.EndForkInChild(GetClient());
}

}  // namespace cuttlefish
