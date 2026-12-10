/*
 * Copyright (C) 2020 The Android Open Source Project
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
#include "cuttlefish/host/libs/config/custom_action_config.h"

#include <stddef.h>

#include <optional>
#include <string>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "json/value.h"

#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {
namespace {

constexpr char kCustomActionInstanceID[] = "instance_id";
constexpr char kCustomActionShellCommand[] = "shell_command";
constexpr char kCustomActionServer[] = "server";
constexpr char kCustomActionDeviceStates[] = "device_states";
constexpr char kCustomActionDeviceStateLidSwitchOpen[] = "lid_switch_open";
constexpr char kCustomActionDeviceStateHingeAngleValue[] = "hinge_angle_value";
constexpr char kCustomActionButton[] = "button";
constexpr char kCustomActionButtons[] = "buttons";
constexpr char kCustomActionButtonCommand[] = "command";
constexpr char kCustomActionButtonTitle[] = "title";
constexpr char kCustomActionButtonIconName[] = "icon_name";

CustomActionInstanceID GetCustomActionInstanceIDFromJson(
    const Json::Value& dictionary) {
  CustomActionInstanceID config;
  config.instance_id = dictionary[kCustomActionInstanceID].asString();
  return config;
}

CustomShellActionConfig GetCustomShellActionConfigFromJson(
    const Json::Value& dictionary) {
  CustomShellActionConfig config;
  // Shell command with one button.
  const Json::Value& button_entry = dictionary[kCustomActionButton];
  config.button = {button_entry[kCustomActionButtonCommand].asString(),
                   button_entry[kCustomActionButtonTitle].asString(),
                   button_entry[kCustomActionButtonIconName].asString()};
  config.shell_command = dictionary[kCustomActionShellCommand].asString();
  return config;
}

CustomActionServerConfig GetCustomActionServerConfigFromJson(
    const Json::Value& dictionary) {
  CustomActionServerConfig config;
  // Action server with possibly multiple buttons.
  for (const Json::Value& button_entry : dictionary[kCustomActionButtons]) {
    config.buttons.push_back(
        {button_entry[kCustomActionButtonCommand].asString(),
         button_entry[kCustomActionButtonTitle].asString(),
         button_entry[kCustomActionButtonIconName].asString()});
  }
  config.server = dictionary[kCustomActionServer].asString();
  return config;
}

CustomDeviceStateActionConfig GetCustomDeviceStateActionConfigFromJson(
    const Json::Value& dictionary) {
  CustomDeviceStateActionConfig config;
  // Device state(s) with one button.
  // Each button press cycles to the next state, then repeats to the first.
  const Json::Value& button_entry = dictionary[kCustomActionButton];
  config.button = {button_entry[kCustomActionButtonCommand].asString(),
                   button_entry[kCustomActionButtonTitle].asString(),
                   button_entry[kCustomActionButtonIconName].asString()};
  for (const Json::Value& device_state_entry :
       dictionary[kCustomActionDeviceStates]) {
    DeviceState state;
    if (device_state_entry.isMember(kCustomActionDeviceStateLidSwitchOpen)) {
      state.lid_switch_open =
          device_state_entry[kCustomActionDeviceStateLidSwitchOpen].asBool();
    }
    if (device_state_entry.isMember(kCustomActionDeviceStateHingeAngleValue)) {
      state.hinge_angle_value =
          device_state_entry[kCustomActionDeviceStateHingeAngleValue].asInt();
    }
    config.device_states.push_back(state);
  }
  return config;
}

Json::Value ToJson(const CustomActionInstanceID& custom_action) {
  Json::Value json;
  json[kCustomActionInstanceID] = custom_action.instance_id;
  return json;
}

Json::Value ToJson(const CustomShellActionConfig& custom_action) {
  Json::Value json;
  // Shell command with one button.
  json[kCustomActionShellCommand] = custom_action.shell_command;
  json[kCustomActionButton] = Json::Value();
  json[kCustomActionButton][kCustomActionButtonCommand] =
      custom_action.button.command;
  json[kCustomActionButton][kCustomActionButtonTitle] =
      custom_action.button.title;
  json[kCustomActionButton][kCustomActionButtonIconName] =
      custom_action.button.icon_name;
  return json;
}

Json::Value ToJson(const CustomActionServerConfig& custom_action) {
  Json::Value json;
  // Action server with possibly multiple buttons.
  json[kCustomActionServer] = custom_action.server;
  json[kCustomActionButtons] = Json::Value(Json::arrayValue);
  for (const ControlPanelButton& button : custom_action.buttons) {
    Json::Value button_entry;
    button_entry[kCustomActionButtonCommand] = button.command;
    button_entry[kCustomActionButtonTitle] = button.title;
    button_entry[kCustomActionButtonIconName] = button.icon_name;
    json[kCustomActionButtons].append(button_entry);
  }
  return json;
}

Json::Value ToJson(const CustomDeviceStateActionConfig& custom_action) {
  Json::Value json;
  // Device state(s) with one button.
  json[kCustomActionDeviceStates] = Json::Value(Json::arrayValue);
  for (const DeviceState& device_state : custom_action.device_states) {
    Json::Value device_state_entry;
    if (device_state.lid_switch_open) {
      device_state_entry[kCustomActionDeviceStateLidSwitchOpen] =
          *device_state.lid_switch_open;
    }
    if (device_state.hinge_angle_value) {
      device_state_entry[kCustomActionDeviceStateHingeAngleValue] =
          *device_state.hinge_angle_value;
    }
    json[kCustomActionDeviceStates].append(device_state_entry);
  }
  json[kCustomActionButton] = Json::Value();
  json[kCustomActionButton][kCustomActionButtonCommand] =
      custom_action.button.command;
  json[kCustomActionButton][kCustomActionButtonTitle] =
      custom_action.button.title;
  json[kCustomActionButton][kCustomActionButtonIconName] =
      custom_action.button.icon_name;
  return json;
}

size_t GetInstanceOrder(const std::string& id_str) {
  size_t instance_index = 0;
  const CuttlefishConfig* const config = CuttlefishConfig::Get();
  CHECK(config) << "Could not open cuttlefish config";
  for (const CuttlefishConfig::InstanceSpecific& instance :
       config->Instances()) {
    if (instance.id() == id_str) {
      break;
    }
    instance_index++;
  }
  return instance_index;
}

}  // namespace

std::optional<size_t> CustomActionConfig::InstanceIndex(
    const std::string& id_str) const {
  if (instance_actions_.empty()) {
    return std::nullopt;
  }
  size_t instance_index = 0;
  if (!id_str.empty()) {
    instance_index = GetInstanceOrder(id_str);
  }
  if (instance_index >= instance_actions_.size()) {
    instance_index = 0;
  }
  return instance_index;
}

std::vector<CustomShellActionConfig> CustomActionConfig::CustomShellActions(
    const std::string& id_str) const {
  const std::optional<size_t> index = InstanceIndex(id_str);
  if (!index.has_value()) {
    // No Custom Action input, return empty vector
    return {};
  }
  return instance_actions_[*index].custom_shell_actions_;
}

std::vector<CustomActionServerConfig> CustomActionConfig::CustomActionServers(
    const std::string& id_str) const {
  const std::optional<size_t> index = InstanceIndex(id_str);
  if (!index.has_value()) {
    // No Custom Action input, return empty vector
    return {};
  }
  return instance_actions_[*index].custom_action_servers_;
}

std::vector<CustomDeviceStateActionConfig>
CustomActionConfig::CustomDeviceStateActions(const std::string& id_str) const {
  const std::optional<size_t> index = InstanceIndex(id_str);
  if (!index.has_value()) {
    // No Custom Action input, return empty vector
    return {};
  }
  return instance_actions_[*index].custom_device_state_actions_;
}

std::string CustomActionConfig::Name() const { return "CustomActionConfig"; }

Json::Value CustomActionConfig::Serialize() const {
  Json::Value actions_array(Json::arrayValue);
  for (const InstanceActions& each_instance_actions : instance_actions_) {
    actions_array.append(
        ToJson(each_instance_actions.custom_action_instance_id_));
    for (const CustomShellActionConfig& action :
         each_instance_actions.custom_shell_actions_) {
      actions_array.append(ToJson(action));
    }
    for (const CustomActionServerConfig& action :
         each_instance_actions.custom_action_servers_) {
      actions_array.append(ToJson(action));
    }
    for (const CustomDeviceStateActionConfig& action :
         each_instance_actions.custom_device_state_actions_) {
      actions_array.append(ToJson(action));
    }
  }
  return actions_array;
}

bool CustomActionConfig::Deserialize(const Json::Value& custom_actions_json) {
  return AddJsonCustomActionConfigs(custom_actions_json);
}

void CustomActionConfig::AddEmptyJsonCustomActionConfigs() {
  InstanceActions instance_action;
  instance_action.custom_action_instance_id_.instance_id =
      std::to_string(instance_actions_.size());
  instance_actions_.push_back(instance_action);
}

bool CustomActionConfig::AddJsonCustomActionConfigs(
    const Json::Value& custom_action_array) {
  if (custom_action_array.type() != Json::arrayValue) {
    LOG(ERROR) << "Expected a JSON array of custom actions";
    return false;
  }
  InstanceActions instance_action;
  instance_action.custom_action_instance_id_.instance_id = "-1";

  for (const Json::Value& custom_action : custom_action_array) {
    // for multi-instances case, assume instance_id, shell_command,
    // server and device_states comes together before next instance
    const bool has_instance_id =
        custom_action.isMember(kCustomActionInstanceID);
    const bool has_shell_command =
        custom_action.isMember(kCustomActionShellCommand);
    const bool has_server = custom_action.isMember(kCustomActionServer);
    const bool has_device_states =
        custom_action.isMember(kCustomActionDeviceStates);
    if (!!has_shell_command + !!has_server + !!has_device_states +
            !!has_instance_id !=
        1) {
      LOG(ERROR) << "Custom action must contain exactly one of "
                    "shell_command, server, device_states or instance_id";
      return false;
    }

    if (has_shell_command) {
      const CustomShellActionConfig config =
          GetCustomShellActionConfigFromJson(custom_action);
      instance_action.custom_shell_actions_.push_back(config);
    } else if (has_server) {
      const CustomActionServerConfig config =
          GetCustomActionServerConfigFromJson(custom_action);
      instance_action.custom_action_servers_.push_back(config);
    } else if (has_device_states) {
      const CustomDeviceStateActionConfig config =
          GetCustomDeviceStateActionConfigFromJson(custom_action);
      instance_action.custom_device_state_actions_.push_back(config);
    } else if (has_instance_id) {
      const CustomActionInstanceID config =
          GetCustomActionInstanceIDFromJson(custom_action);
      if (instance_action.custom_action_instance_id_.instance_id != "-1") {
        // already has instance id, start a new instance
        instance_actions_.push_back(instance_action);
        instance_action = InstanceActions();
      }
      instance_action.custom_action_instance_id_ = config;
    } else {
      LOG(ERROR) << "Unknown custom action type.";
      return false;
    }
  }
  if (instance_action.custom_action_instance_id_.instance_id == "-1") {
    // default id "-1" which means no instance id assigned yet
    // at this time, just assign the # of instance as ID
    instance_action.custom_action_instance_id_.instance_id =
        std::to_string(instance_actions_.size());
  }
  instance_actions_.push_back(instance_action);
  return true;
}

}  // namespace cuttlefish
