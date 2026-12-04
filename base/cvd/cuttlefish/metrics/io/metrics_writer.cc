/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include "cuttlefish/metrics/io/metrics_writer.h"

#include <chrono>
#include <string>

#include "absl/strings/string_view.h"
#include "fmt/chrono.h"  // IWYU pragma: keep
#include "fmt/format.h"
#include "google/protobuf/text_format.h"

#include "cuttlefish/common/libs/utils/random.h"
#include "cuttlefish/files/write_new_file.h"
#include "cuttlefish/metrics/external_proto/cf_log.pb.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

using logs::proto::wireless::android::cuttlefish::CuttlefishLogEvent;

std::string GenerateFilenameSuffix() {
  const std::string nums("0123456789");
  return GenerateRandomString(nums, 10);
}

}  // namespace

Result<void> WriteMetricsEvent(absl::string_view event_type_label,
                               absl::string_view metrics_directory,
                               const CuttlefishLogEvent& cf_log_event) {
  const std::string event_filepath =
      fmt::format("{}/{}_{}_{}.txtpb", metrics_directory, event_type_label,
                  std::chrono::system_clock::now(), GenerateFilenameSuffix());
  std::string text_proto_out;
  CF_EXPECT(google::protobuf::TextFormat::PrintToString(cf_log_event,
                                                        &text_proto_out),
            "Failed to serialize CuttlefishLogEvent");
  CF_EXPECT(WriteNewFile(event_filepath, text_proto_out));
  return {};
}

}  // namespace cuttlefish
