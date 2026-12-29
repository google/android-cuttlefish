//
// Copyright (C) 2021 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "cuttlefish/host/libs/vm_manager/crosvm_builder.h"

#include <stddef.h>

#include <optional>
#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/str_join.h"
#include "absl/strings/string_view.h"
#include "fmt/format.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/common/libs/utils/json.h"
#include "cuttlefish/files/directory_exists.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/known_paths.h"
#include "cuttlefish/host/libs/config/mte.h"
#include "cuttlefish/host/libs/vm_manager/crosvm_cpu.h"
#include "cuttlefish/host/libs/vm_manager/pci.h"
#include "cuttlefish/process/command.h"
#include "cuttlefish/process/subprocess.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

std::string MacCrosvmArgument(std::optional<absl::string_view> mac) {
  return mac.has_value() ? fmt::format(",mac={}", mac.value()) : "";
}

}  // namespace

std::string CrosvmBuilder::FormatPciArgument(std::optional<pci::Address> pci) {
  return pci.has_value() ? fmt::format(",pci-address={}", pci.value().Id())
                         : "";
}

CrosvmBuilder::CrosvmBuilder() : command_("crosvm") {}

void CrosvmBuilder::ApplyProcessRestarter(
    const std::string& crosvm_binary, const std::string& first_time_argument,
    int exit_code) {
  command_.SetExecutableAndName(ProcessRestarterBinary());
  command_.AddParameter("-when_exited_with_code=", exit_code);
  command_.AddParameter("-ignore_sigtstp");
  if (!first_time_argument.empty()) {
    command_.AddParameter("-first_time_argument=", first_time_argument);
  }
  command_.AddParameter("--");
  command_.AddParameter(crosvm_binary);
  // Flag allows exit codes other than 0 or 1, must be before command argument
  command_.AddParameter("--extended-status");
}

void CrosvmBuilder::AddControlSocket(const std::string& control_socket,
                                     const std::string& executable_path) {
  auto stopper = [executable_path, control_socket]() {
    Command stop_cmd(executable_path);
    stop_cmd.AddParameter("stop");
    stop_cmd.AddParameter(control_socket);
    return stop_cmd.Start().Wait() == 0 ? StopperResult::kSuccess
                                        : StopperResult::kFailure;
  };
  command_.SetStopper(KillSubprocessFallback(stopper));
  command_.AddParameter("--socket=", control_socket);
}

Result<void> CrosvmBuilder::AddCpus(size_t cpus,
                                    const std::string& vcpu_config_path,
                                    Mte mte) {
  if (!vcpu_config_path.empty()) {
    Json::Value vcpu_config_json = CF_EXPECT(LoadFromFile(vcpu_config_path));

    CF_EXPECT(AddCpus(vcpu_config_json, mte));
  } else {
    AddCpus(cpus, mte);
  }
  return {};
}

Result<void> CrosvmBuilder::AddCpus(const Json::Value& vcpu_config_json,
                                    Mte mte) {
  std::vector<std::string> cpu_args =
      CF_EXPECT(CrosvmCpuArguments(vcpu_config_json, mte));

  for (const std::string& cpu_arg : cpu_args) {
    command_.AddParameter(cpu_arg);
  }
  return {};
}

void CrosvmBuilder::AddCpus(size_t cpus, Mte mte) {
  std::vector<std::string> cpus_params;
  cpus_params.push_back(std::to_string(cpus));
  if (HostArch() == Arch::Arm64) {
    cpus_params.push_back("sve=[auto=true]");
  }
  if (mte == Mte::kAuto) {
    cpus_params.push_back("mte=[auto]");
  }

  command_.AddParameter("--cpus");
  command_.AddParameter(absl::StrJoin(cpus_params, ","));
}

void CrosvmBuilder::AddHvcSink() {
  command_.AddParameter("--serial=hardware=virtio-console,num=", ++hvc_num_,
                        ",type=sink");
}
void CrosvmBuilder::AddHvcReadOnly(const std::string& output, bool console) {
  command_.AddParameter("--serial=hardware=virtio-console,num=", ++hvc_num_,
                        ",type=file,path=", output,
                        console ? ",console=true" : "");
}
void CrosvmBuilder::AddHvcReadWrite(const std::string& output,
                                    const std::string& input) {
  command_.AddParameter("--serial=hardware=virtio-console,num=", ++hvc_num_,
                        ",type=file,path=", output, ",input=", input);
}
void CrosvmBuilder::AddHvcSocket(const std::string& socket) {
  command_.AddParameter(
      "--serial=hardware=virtio-console,num=", ++hvc_num_,
      ",type=unix-stream,input-unix-stream=true,path=", socket);
}
int CrosvmBuilder::AddVirtioConsoleMultiport() {
  // Reuse hvc_num_ to allocate a unique crosvm --serial num= (called after
  // the HvcNum() + disk_num check).
  int device_num = ++hvc_num_;
  command_.AddParameter("--serial=hardware=virtio-console,num=", device_num,
                        ",multiport");
  return device_num;
}
void CrosvmBuilder::AddVirtioConsolePort(int device_num,
                                         const std::string& name,
                                         const std::string& output,
                                         const std::string& input) {
  command_.AddParameter("--virtio-console-port=type=file,name=", name,
                        ",path=", output, ",input=", input,
                        ",device-num=", device_num);
}

void CrosvmBuilder::AddCommonVmFlags(const CrosvmCommonVmFlags& flags) {
  if (!flags.kvm_path.empty()) {
    command_.AddParameter("--hypervisor=kvm[device=", flags.kvm_path, "]");
  }
  // Disable USB passthrough. It isn't needed for any key use cases and it is
  // not compatible with crosvm suspend-resume support yet (b/266622743).
  // TODO: Allow it to be turned back on using a flag.
  if (!flags.enable_usb) {
    command_.AddParameter("--no-usb");
  }
  command_.AddParameter("--core-scheduling=false");
  command_.AddParameter("--vhost-user-connect-timeout-ms=", 30 * 1000);
  if (!flags.use_balloon) {
    command_.AddParameter("--no-balloon");
  }
  if (!flags.use_rng) {
    command_.AddParameter("--no-rng");
  }
  if (flags.vhost_user_rtc) {
    AddVhostUser("rtc", std::string(flags.vhost_user_rtc_socket));
  }
}

void CrosvmBuilder::AddSandbox(bool enable_sandbox,
                               const std::string& seccomp_policy_dir) {
  if (enable_sandbox) {
    const bool seccomp_exists = DirectoryExists(seccomp_policy_dir);
    const bool var_empty_available = DirectoryExists(kCrosvmVarEmptyDir);
    if (seccomp_exists && var_empty_available) {
      command_.AddParameter("--seccomp-policy-dir=", seccomp_policy_dir);
    } else {
      VLOG(0) << "Relying on crosvm built-in sandboxing";
    }
  } else {
    command_.AddParameter("--disable-sandbox");
  }
}

void CrosvmBuilder::AddReadOnlyDisk(const std::string& path,
                                    std::optional<pci::Address> pci) {
  command_.AddParameter("--block=path=", path, ",ro=true",
                        FormatPciArgument(pci));
}

void CrosvmBuilder::AddReadWriteDisk(const std::string& path,
                                     std::optional<pci::Address> pci) {
  command_.AddParameter("--block=path=", path, FormatPciArgument(pci));
}

void CrosvmBuilder::AddSerialSink() {
  command_.AddParameter("--serial=hardware=serial,num=", ++serial_num_,
                        ",type=sink");
}
void CrosvmBuilder::AddSerialConsoleReadOnly(const std::string& output) {
  command_.AddParameter("--serial=hardware=serial,num=", ++serial_num_,
                        ",type=file,path=", output, ",earlycon=true");
}
void CrosvmBuilder::AddSerialConsoleReadWrite(const std::string& output,
                                              const std::string& input,
                                              bool earlycon) {
  command_.AddParameter("--serial=hardware=serial,num=", ++serial_num_,
                        ",type=file,path=", output, ",input=", input,
                        earlycon ? ",earlycon=true" : "");
}
void CrosvmBuilder::AddSerial(const std::string& output,
                              const std::string& input) {
  command_.AddParameter("--serial=hardware=serial,num=", ++serial_num_,
                        ",type=file,path=", output, ",input=", input);
}

void CrosvmBuilder::AddTap(const std::string& tap_name,
                           std::optional<absl::string_view> mac,
                           const std::optional<pci::Address>& pci,
                           bool vhost_net) {
  command_.AddParameter("--net=tap-name=", tap_name, MacCrosvmArgument(mac),
                        FormatPciArgument(pci), vhost_net ? ",vhost-net" : "");
}

void CrosvmBuilder::AddVhostUser(const std::string& type,
                                 const std::string& socket_path,
                                 int max_queue_size) {
  command_.AddParameter("--vhost-user=type=", type, ",socket=", socket_path,
                        ",max-queue-size=", max_queue_size);
}

int CrosvmBuilder::HvcNum() { return hvc_num_; }

Command& CrosvmBuilder::Cmd() { return command_; }

}  // namespace cuttlefish
