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

#include "cuttlefish/host/libs/tracing/tracing.h"

#include <string_view>

#include "cuttlefish/host/libs/tracing/tracing_state.h"

namespace cuttlefish {

bool IsTracingEnabled() { return TracingState::Get().IsEnabled(); }

ScopedTrace::ScopedTrace(const std::string_view str)
    : active_(TracingState::Get().IsEnabled()) {
  if (active_) {
    TracingState::Get().TraceBegin(str);
  }
}

ScopedTrace::~ScopedTrace() {
  if (active_) {
    TracingState::Get().TraceEnd();
  }
}

ScopedForkTrace::ScopedForkTrace(const std::string_view name)
    : parent_pid_(TracingState::Get().IsEnabled()
                      ? TracingState::Get().BeginFork(name)
                      : 0) {}

ScopedForkTrace::~ScopedForkTrace() {
  if (parent_pid_ != 0) {
    TracingState::Get().EndFork(parent_pid_);
  }
}

}  // namespace cuttlefish
