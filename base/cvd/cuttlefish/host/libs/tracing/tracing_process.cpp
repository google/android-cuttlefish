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

#include "cuttlefish/host/libs/tracing/tracing_process.h"

#include <stdint.h>

#include <optional>
#include <string_view>

#include "cuttlefish/host/libs/tracing/tracing_state.h"
#include "cuttlefish/host/libs/tracing/tracing_utils.h"

namespace cuttlefish {

std::optional<uint64_t> TraceEmitOutgoingFlow(const std::string_view name) {
  return TracingState::Get().EmitOutgoingFlow(name);
}

std::string_view TracingSocketPathEnvVar() { return kTracingSocketPathEnv; }

std::string_view TracingParentFlowIdEnvVar() { return kTracingParentFlowIdEnv; }

}  // namespace cuttlefish
