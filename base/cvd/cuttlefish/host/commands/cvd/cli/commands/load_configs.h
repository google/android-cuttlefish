/*
 * Copyright (C) 2022 The Android Open Source Project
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

#include <optional>
#include <string>

#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/flag_parser/flag.h"
#include "cuttlefish/host/commands/cvd/cli/command_request.h"
#include "cuttlefish/host/commands/cvd/cli/commands/command_handler.h"
#include "cuttlefish/host/commands/cvd/cli/help_format.h"
#include "cuttlefish/host/commands/cvd/cli/parser/load_configs_parser.h"
#include "cuttlefish/host/commands/cvd/instances/instance_manager.h"
#include "cuttlefish/host/commands/cvd/instances/local_instance_group.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {

Result<InstanceGroupParams> BuildLoadConfigInstanceGroupParams(
    const cvd::config::EnvironmentSpecification& env_spec);

/*
cvd load component is responsible of loading, translation and creation of
cuttlefish instances based on input json configuration file
*/
class LoadConfigsCommand : public CvdCommandHandler {
 public:
  LoadConfigsCommand(InstanceManager& instance_manager);
  ~LoadConfigsCommand() = default;

  Result<void> Handle(const CommandRequest& request) override;
  std::vector<std::string> CmdList() const override;
  std::string SummaryHelp() const override;
  std::vector<HelpParagraph> Description() const override;
  Result<std::vector<Flag>> Flags(const CommandRequest&) override;
  bool RequiresHostConfiguration() const override { return true; }

  static std::vector<HelpParagraph> CommonCommandDescription();

 private:
  Result<void> LoadGroup(const CommandRequest& request,
                         LocalInstanceGroup& group, CvdFlags cvd_flags,
                         std::optional<Fd> in_progress_lock);

  InstanceManager& instance_manager_;
  LoadFlags flags_;
};

}  // namespace cuttlefish
