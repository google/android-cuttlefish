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

#include <atomic>
#include <memory>
#include <string>

#include "cuttlefish/common/libs/fs/shared_fd.h"
#include "cuttlefish/host/libs/tracing/tracing.pb.h"

namespace cuttlefish {

class TracingClient {
 public:
  static std::unique_ptr<TracingClient> Create(const std::string& socket_path);
  static std::unique_ptr<TracingClient> CreateFromEnv();

  ~TracingClient() = default;

  TracingClient(const TracingClient&) = delete;
  TracingClient& operator=(const TracingClient&) = delete;

  // Thread-safe: performs a single non-blocking SOCK_DGRAM send().
  void SendEventProto(const TraceEventProto& proto) const;

 private:
  explicit TracingClient(SharedFD socket);

  const SharedFD socket_;
  mutable std::atomic<bool> error_logged_{false};
};

}  // namespace cuttlefish
