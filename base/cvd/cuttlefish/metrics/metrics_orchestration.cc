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

#include "cuttlefish/metrics/metrics_orchestration.h"

#include <unistd.h>

#include <chrono>
#include <string>

#include "absl/log/log.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/host/commands/cvd/version/version.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/metrics/conversion/metrics_data.h"
#include "cuttlefish/metrics/external_proto/cf_log.pb.h"
#include "cuttlefish/metrics/host/host_metrics.h"
#include "cuttlefish/metrics/io/enabled.h"
#include "cuttlefish/metrics/io/metrics_transmitter.h"
#include "cuttlefish/metrics/io/metrics_writer.h"
#include "cuttlefish/metrics/io/unique_id_file.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

using logs::proto::wireless::android::cuttlefish::CuttlefishLogEvent;

std::chrono::milliseconds GetEpochTime() {
  auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now);
}

}  // namespace

Result<void> SetUpMetrics(const std::string& metrics_directory) {
  CF_EXPECT(EnsureDirectoryExists(metrics_directory));
  CF_EXPECT(GenerateSessionIdFile(metrics_directory));
  Result<void> user_id_result = GenerateUserIdFile();
  if (!user_id_result) {
    VLOG(0) << "Failed to generate user ID file:  " << user_id_result.error();
  }
  return {};
}

ScopedLogger CreateLogger(absl::string_view metrics_directory) {
  MetadataLevel metadata_level =
      isatty(0) ? MetadataLevel::ONLY_MESSAGE : MetadataLevel::FULL;
  return ScopedLogger(
      SeverityTarget::FromFile(
          fmt::format("{}/{}", metrics_directory, kLogNameMetricsV2),
          metadata_level),
      "");
}

Result<MetricsData> GatherMetrics(const MetricsInput& metrics_input) {
  return MetricsData{
      .session_id =
          CF_EXPECT(ReadSessionIdFile(metrics_input.metrics_directory)),
      .cf_common_version = GetVersionIds().ToString(),
      .now = GetEpochTime(),
      .host_metrics = CF_EXPECT(GetHostMetrics()),
  };
}

Result<void> OutputMetrics(absl::string_view event_type_label,
                           absl::string_view metrics_directory,
                           const MetricsData& metrics_data) {
  if (AreMetricsEnabled()) {
    const CuttlefishLogEvent cf_log_event =
        BuildCuttlefishLogEvent(metrics_data);
    CF_EXPECT(TransmitMetrics(TransmitterPath(), cf_log_event));
    // The transmission step is intentionally before writing the event file.
    // This ordering allows the existence of the event file to be a positive
    // signal all of the metrics logic was run.
    CF_EXPECT(
        WriteMetricsEvent(event_type_label, metrics_directory, cf_log_event));
  }
  return {};
}

}  // namespace cuttlefish
