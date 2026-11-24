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

#include "cuttlefish/metrics/device_metrics_orchestration.h"

#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_split.h"
#include "fmt/format.h"

#include "cuttlefish/common/libs/utils/tee_logging.h"
#include "cuttlefish/files/file_exists.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/metrics/conversion/metrics_data.h"
#include "cuttlefish/metrics/guest/device_event_type.h"
#include "cuttlefish/metrics/guest/guest_metrics.h"
#include "cuttlefish/metrics/guest/parsed_flags.h"
#include "cuttlefish/metrics/io/notification.h"
#include "cuttlefish/metrics/metrics_orchestration.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

struct DeviceMetricsInput {
  MetricsInput base_input;
  Guests guests;
};

std::vector<GuestInfo> GetGuestInfos(
    const std::string& group_product_out,
    const std::vector<LocalInstance>& instances) {
  std::vector<GuestInfo> result;

  // Split always returns at least one element
  std::vector<std::string> product_out_paths =
      absl::StrSplit(group_product_out, ',');
  for (int i = 0; i < instances.size(); i++) {
    auto guest = GuestInfo{
        .instance_id = instances[i].Id(),
    };
    if (product_out_paths.size() > i) {
      guest.product_out = product_out_paths[i];
    } else {  // pad with the first value
      guest.product_out = product_out_paths.front();
    }
    result.emplace_back(guest);
  }
  return result;
}

Result<DeviceMetricsInput> GetDeviceMetricsInput(
    const LocalInstanceGroup& instance_group,
    const DeviceEventType event_type) {
  return DeviceMetricsInput{
      .base_input =
          MetricsInput{
              .metrics_directory = instance_group.MetricsDir(),
          },
      .guests =
          Guests{
              .host_artifacts = instance_group.HostArtifactsPath(),
              .event_type = event_type,
              .parsed_flags = CF_EXPECT(GetParsedFlags()),
              .guest_infos = GetGuestInfos(instance_group.ProductOutPath(),
                                           instance_group.Instances()),
          },
  };
}

Result<MetricsData> GatherDeviceMetrics(
    const DeviceMetricsInput& device_metrics_input) {
  MetricsData metrics_data =
      CF_EXPECT(GatherMetrics(device_metrics_input.base_input));
  metrics_data.guest_metrics =
      CF_EXPECT(GetGuestMetrics(device_metrics_input.guests));
  return metrics_data;
}

Result<void> RunMetrics(const DeviceMetricsInput& metrics_input) {
  CF_EXPECTF(FileExists(metrics_input.base_input.metrics_directory),
             "Metrics directory({}) does not exist.  Perhaps metrics were not "
             "initialized?",
             metrics_input.base_input.metrics_directory);

  const std::string event_type_label =
      DeviceEventTypeString(metrics_input.guests.event_type);
  const MetricsData metrics_data =
      CF_EXPECTF(GatherDeviceMetrics(metrics_input),
                 "Failed to gather all metrics data for {}.", event_type_label);
  CF_EXPECTF(
      OutputMetrics(event_type_label,
                    metrics_input.base_input.metrics_directory, metrics_data),
      "Failed to output metrics for {}.", event_type_label);
  return {};
}

}  // namespace

void GatherVmInstantiationMetrics(const LocalInstanceGroup& instance_group) {
  DisplayPrivacyNotice();
  Result<DeviceMetricsInput> metrics_input_result = GetDeviceMetricsInput(
      instance_group, DeviceEventType::DeviceInstantiation);
  if (!metrics_input_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_input_result.error().FormatForEnv());
    return;
  }
  Result<void> metrics_setup_result =
      SetUpMetrics(metrics_input_result->base_input.metrics_directory);
  if (!metrics_setup_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_setup_result.error().FormatForEnv());
    return;
  }

  ScopedLogger logger =
      CreateLogger(metrics_input_result->base_input.metrics_directory);
  Result<void> run_metrics_result = RunMetrics(*metrics_input_result);
  if (!run_metrics_result.has_value()) {
    VLOG(0) << fmt::format(
        "Failed during metrics gathering and (possible) outputting.  Error: {}",
        run_metrics_result.error().FormatForEnv());
    return;
  }
}

void GatherVmStartMetrics(const LocalInstanceGroup& instance_group) {
  Result<DeviceMetricsInput> metrics_input_result =
      GetDeviceMetricsInput(instance_group, DeviceEventType::DeviceBootStart);
  if (!metrics_input_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_input_result.error().FormatForEnv());
    return;
  }
  // This call should be redundant in typical execution flow, but covers the
  // case where runtime files are wiped between instantiation and some future
  // event.
  Result<void> metrics_setup_result =
      SetUpMetrics(metrics_input_result->base_input.metrics_directory);
  if (!metrics_setup_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_setup_result.error().FormatForEnv());
    return;
  }

  ScopedLogger logger =
      CreateLogger(metrics_input_result->base_input.metrics_directory);
  Result<void> run_metrics_result = RunMetrics(*metrics_input_result);
  if (!run_metrics_result.has_value()) {
    VLOG(0) << fmt::format(
        "Failed during metrics gathering and (possible) outputting.  Error: {}",
        run_metrics_result.error().FormatForEnv());
    return;
  }
}

void GatherVmBootCompleteMetrics(const LocalInstanceGroup& instance_group) {
  Result<DeviceMetricsInput> metrics_input_result = GetDeviceMetricsInput(
      instance_group, DeviceEventType::DeviceBootComplete);
  if (!metrics_input_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_input_result.error().FormatForEnv());
    return;
  }

  ScopedLogger logger =
      CreateLogger(metrics_input_result->base_input.metrics_directory);
  Result<void> run_metrics_result = RunMetrics(*metrics_input_result);
  if (!run_metrics_result.has_value()) {
    VLOG(0) << fmt::format(
        "Failed during metrics gathering and (possible) outputting.  Error: {}",
        run_metrics_result.error().FormatForEnv());
    return;
  }
}

void GatherVmBootFailedMetrics(const LocalInstanceGroup& instance_group) {
  Result<DeviceMetricsInput> metrics_input_result =
      GetDeviceMetricsInput(instance_group, DeviceEventType::DeviceBootFailed);
  if (!metrics_input_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_input_result.error().FormatForEnv());
    return;
  }

  ScopedLogger logger =
      CreateLogger(metrics_input_result->base_input.metrics_directory);
  Result<void> run_metrics_result = RunMetrics(*metrics_input_result);
  if (!run_metrics_result.has_value()) {
    VLOG(0) << fmt::format(
        "Failed during metrics gathering and (possible) outputting.  Error: {}",
        run_metrics_result.error().FormatForEnv());
    return;
  }
}

void GatherVmStopMetrics(const LocalInstanceGroup& instance_group) {
  Result<DeviceMetricsInput> metrics_input_result =
      GetDeviceMetricsInput(instance_group, DeviceEventType::DeviceStop);
  if (!metrics_input_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_input_result.error().FormatForEnv());
    return;
  }
  // This call should be redundant in typical execution flow, but covers the
  // case where runtime files are wiped between instantiation and some future
  // event.
  Result<void> metrics_setup_result =
      SetUpMetrics(metrics_input_result->base_input.metrics_directory);
  if (!metrics_setup_result.has_value()) {
    VLOG(0) << fmt::format("Failed to initialize metrics.  Error: {}",
                           metrics_setup_result.error().FormatForEnv());
    return;
  }

  ScopedLogger logger =
      CreateLogger(metrics_input_result->base_input.metrics_directory);
  Result<void> run_metrics_result = RunMetrics(*metrics_input_result);
  if (!run_metrics_result.has_value()) {
    VLOG(0) << fmt::format(
        "Failed during metrics gathering and (possible) outputting.  Error: {}",
        run_metrics_result.error().FormatForEnv());
    return;
  }
}

}  // namespace cuttlefish
