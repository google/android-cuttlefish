/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "cuttlefish/host/libs/input_connector/event_buffer.h"

#include <cstdint>
#include <cstdlib>
#include <vector>

#include "cuttlefish/common/libs/utils/cf_endian.h"

namespace cuttlefish {

EventBuffer::EventBuffer(size_t num_events) { buffer_.reserve(num_events); }

void EventBuffer::AddEvent(uint16_t type, uint16_t code, int32_t value) {
  buffer_.push_back(
      {.type = Le16(type), .code = Le16(code), .value = Le32(value)});
}

}  // namespace cuttlefish
