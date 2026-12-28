/*
 * Copyright (C) 2018 The Android Open Source Project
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

#include <string>
#include <string_view>

#include "cuttlefish/host/libs/config/cuttlefish_config.h"

namespace cuttlefish {

std::string AccessKregistryPath(const CuttlefishConfig::InstanceSpecific&);
std::string ConsoleInPipeName(const CuttlefishConfig::InstanceSpecific&);
std::string ConsoleOutPipeName(const CuttlefishConfig::InstanceSpecific&);
std::string ConsolePath(const CuttlefishConfig::InstanceSpecific&);
std::string ConsolePipePrefix(const CuttlefishConfig::InstanceSpecific&);
std::string GamepadSocketPath(const CuttlefishConfig::InstanceSpecific&);
std::string GamepadEventsServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string GamepadCaptureServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string HwcomposerPmemPath(const CuttlefishConfig::InstanceSpecific&);
std::string KernelLogPipeName(const CuttlefishConfig::InstanceSpecific& ins);
std::string KeyboardSocketPath(const CuttlefishConfig::InstanceSpecific&);
std::string KeyboardEventsServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string KeyboardCaptureServerPath(
    const CuttlefishConfig::InstanceSpecific&);
std::string LauncherMonitorSocketPath(
    const CuttlefishConfig::InstanceSpecific&);
std::string LogcatPath(const CuttlefishConfig::InstanceSpecific&);
std::string LogcatPipeName(const CuttlefishConfig::InstanceSpecific&);
std::string MouseSocketPath(const CuttlefishConfig::InstanceSpecific&);
std::string MouseEventsServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string MouseCaptureServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string PflashPath(const CuttlefishConfig::InstanceSpecific&);
std::string PstorePath(const CuttlefishConfig::InstanceSpecific&);
std::string RotarySocketPath(const CuttlefishConfig::InstanceSpecific&);
std::string RotaryEventsServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string RotaryCaptureServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string SwitchesSocketPath(const CuttlefishConfig::InstanceSpecific&);
std::string SwitchesEventsServerPath(const CuttlefishConfig::InstanceSpecific&);
std::string SwitchesCaptureServerPath(
    const CuttlefishConfig::InstanceSpecific&);
std::string RestoreAdbdPipeName(const CuttlefishConfig::InstanceSpecific&);
std::string VhostUserRtcSocketPath(const CuttlefishConfig::InstanceSpecific&,
                                   std::string_view suffix = "");

}  // namespace cuttlefish
