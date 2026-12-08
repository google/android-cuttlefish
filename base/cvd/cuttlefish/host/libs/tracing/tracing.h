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

#include <string>
#include <string_view>

#include "absl/strings/str_format.h"

namespace cuttlefish {

bool IsTracingEnabled();

void TraceEventBegin(std::string_view str);
void TraceEventEnd();

uint64_t TraceForkBegin(std::string_view name);
void TraceForkEnd(uint64_t parent_pid);

class ScopedTrace {
 public:
  explicit inline ScopedTrace(std::string_view str)
      : active_(IsTracingEnabled()) {
    if (active_) {
      TraceEventBegin(str);
    }
  }

  inline ~ScopedTrace() {
    if (active_) {
      TraceEventEnd();
    }
  }

  ScopedTrace(const ScopedTrace&) = delete;
  ScopedTrace& operator=(const ScopedTrace&) = delete;

 private:
  bool active_;
};

// Connects a fork()-without-exec() (including double-forks via daemon()) with a
// global Perfetto flow arrow: emits the outgoing event in the parent upon
// construction and terminates it in a surviving child on its first trace event
// or when leaving scope, whichever comes first.
class ScopedForkTrace {
 public:
  explicit inline ScopedForkTrace(std::string_view name)
      : parent_pid_(IsTracingEnabled() ? TraceForkBegin(name) : 0) {}

  inline ~ScopedForkTrace() {
    if (parent_pid_ != 0) {
      TraceForkEnd(parent_pid_);
    }
  }

  ScopedForkTrace(const ScopedForkTrace&) = delete;
  ScopedForkTrace& operator=(const ScopedForkTrace&) = delete;

 private:
  uint64_t parent_pid_;
};

#define CF_SCOPED_TRACE_VAR_NAME2(x, y) x##y
#define CF_SCOPED_TRACE_VAR_NAME(x, y) CF_SCOPED_TRACE_VAR_NAME2(x, y)

#define CF_TRACE(str)                                                          \
  ::cuttlefish::ScopedTrace CF_SCOPED_TRACE_VAR_NAME(cf_internal_tracer_line_, \
                                                     __LINE__)(str)

#define CF_TRACEF(format, ...)                               \
  ::cuttlefish::ScopedTrace CF_SCOPED_TRACE_VAR_NAME(        \
      cf_internal_tracer_line_,                              \
      __LINE__)(::cuttlefish::IsTracingEnabled()             \
                    ? absl::StrFormat(format, ##__VA_ARGS__) \
                    : std::string())

#define CF_TRACE_FORK(str)                                \
  ::cuttlefish::ScopedForkTrace CF_SCOPED_TRACE_VAR_NAME( \
      cf_internal_fork_tracer_line_, __LINE__)(str)

}  // namespace cuttlefish
