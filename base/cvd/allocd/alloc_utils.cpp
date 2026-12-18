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
#include "allocd/alloc_utils.h"

#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/log/log.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"

#include "allocd/alloc_driver.h"
#include "cuttlefish/common/libs/fs/fd.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/network.h"
#include "cuttlefish/files/ensure_owned_directory_exists.h"
#include "cuttlefish/host/commands/cvd/utils/common.h"
#include "cuttlefish/process/execute.h"
#include "cuttlefish/process/proc_file_utils.h"
#include "cuttlefish/result/result.h"

#ifdef __linux__
#include <linux/if_tun.h>
#endif

namespace cuttlefish {

namespace {

Result<std::string> SearchForDnsmasq() {
  Result<std::string> p = Search(cuttlefish::Path(), "dnsmasq");
  if (p.has_value()) {
    return p;
  }

  return CF_EXPECT(Search({"/usr/sbin", "/sbin"}, "dnsmasq"));
}

Result<std::string> DnsmasqPidFile(absl::string_view bridge_name) {
  CF_EXPECT(EnsureDirectoryExists(CvdDir(), 01777));
  CF_EXPECT(EnsureOwnedDirectoryExists(PerUserDir(), 0750, getuid()));
  return absl::StrCat(PerUserDir(), "/cuttlefish-dnsmasq-", bridge_name,
                      ".pid");
}

std::optional<pid_t> ReadDnsmasqPid(absl::string_view bridge_name) {
  const Result<std::string> pid_file = DnsmasqPidFile(bridge_name);
  if (!pid_file.has_value()) {
    return std::nullopt;
  }
  const Result<std::string> contents = ReadFileContents(*pid_file);
  pid_t pid = 0;
  if (!contents.has_value() || !absl::SimpleAtoi(*contents, &pid) || pid <= 0) {
    return std::nullopt;
  }
  const Result<std::vector<std::string>> args = GetCmdArgs(pid);
  const std::string flag = absl::StrCat("--pid-file=", *pid_file);
  if (!args.has_value() ||
      std::find(args->begin(), args->end(), flag) == args->end()) {
    return std::nullopt;
  }
  return pid;
}

bool DnsmasqAlive(absl::string_view bridge_name) {
  const std::optional<pid_t> pid = ReadDnsmasqPid(bridge_name);
  return pid.has_value() && ProcessAlive(*pid);
}

bool StartBridgeDnsmasq(absl::string_view bridge_name,
                        absl::string_view ipaddr) {
  return StartDnsmasq(bridge_name, absl::StrFormat("%s.1", ipaddr),
                      absl::StrFormat("%s.2,%s.255", ipaddr, ipaddr));
}

}  // namespace

bool CreateEthernetIface(absl::string_view name,
                         absl::string_view bridge_name) {
  // assume bridge exists

  if (!CreateTap(name)) {
    return false;
  }

  if (!LinkTapToBridge(name, bridge_name).has_value()) {
    CleanupEthernetIface(name);
    return false;
  }

  return true;
}

std::string MobileGatewayName(absl::string_view ipaddr, uint16_t id) {
  std::stringstream ss;
  ss << ipaddr << "." << (4 * id - 3);
  return ss.str();
}

std::string MobileNetworkName(absl::string_view ipaddr,
                              absl::string_view netmask, uint16_t id) {
  std::stringstream ss;
  ss << ipaddr << "." << (4 * id - 4) << netmask;
  return ss.str();
}

bool CreateMobileIface(absl::string_view name, uint16_t id,
                       absl::string_view ipaddr) {
  if (id > kMaxIfaceNameId) {
    LOG(ERROR) << "ID exceeds maximum value to assign a netmask: " << id;
    return false;
  }

  auto gateway = MobileGatewayName(ipaddr, id);

  if (!CreateTap(name)) {
    return false;
  }

  if (!AddGateway(name, gateway, kMobileNetmask).has_value()) {
    DestroyIface(name);
    return false;
  }

  return true;
}

bool DestroyMobileIface(absl::string_view name, uint16_t id,
                        absl::string_view ipaddr) {
  if (id > kMaxIfaceNameId) {
    LOG(ERROR) << "ID exceeds maximum value to assign a netmask: " << id;
    return false;
  }

  auto gateway = MobileGatewayName(ipaddr, id);

  (void)DestroyGateway(name, gateway, kMobileNetmask);
  return DestroyIface(name);
}

bool DestroyEthernetIface(absl::string_view name) { return DestroyIface(name); }

void CleanupEthernetIface(absl::string_view name) { DestroyIface(name); }

bool CreateTap(absl::string_view name) {
  LOG(INFO) << "Attempt to create tap interface: " << name;
  if (!AddTapIface(name).has_value()) {
    LOG(WARNING) << "Failed to create tap interface: " << name;
    return false;
  }

  if (!BringUpIface(name).has_value()) {
    LOG(WARNING) << "Failed to bring up tap interface: " << name;
    (void)DeleteIface(name);
    return false;
  }

  return true;
}

#ifdef __linux__
Result<void> ValidateTapInterfaceIsUsable(const std::string& interface_name) {
  CF_EXPECT(NetworkInterfaceExists(interface_name),
            "Tap interface does not exist. Ensure "
            "\"cuttlefish-host-resources.service\" is running (start with "
            "\"sudo systemctl start cuttlefish-host-resources.service\").");

  constexpr auto kTunTapDev = "/dev/net/tun";

  Fd tap_fd = CF_EXPECT(Fd::Open(kTunTapDev, O_RDWR | O_NONBLOCK));

  struct ifreq ifr;
  memset(&ifr, 0, sizeof(ifr));
  ifr.ifr_flags = IFF_TAP | IFF_NO_PI | IFF_VNET_HDR;
  strncpy(ifr.ifr_name, interface_name.c_str(), IFNAMSIZ);

  int err = tap_fd.Ioctl(TUNSETIFF, &ifr);
  CF_EXPECTF(err == 0, "Unable to connect to tap interface: {}",
             tap_fd.StrError());

  return {};
}
#endif

bool DestroyIface(absl::string_view name) {
  if (!ShutdownIface(name).has_value()) {
    LOG(WARNING) << "Failed to shutdown tap interface: " << name;
    // the interface might have already shutdown ... so ignore and try to remove
    // the interface. In the future we could read from the pipe and handle this
    // case more elegantly
  }

  if (!DeleteIface(name).has_value()) {
    LOG(WARNING) << "Failed to delete tap interface: " << name;
    return false;
  }

  return true;
}

bool DestroyBridge(absl::string_view name) {
  Result<bool> r = BridgeInUse(name);
  if (!r.has_value()) {
    return false;
  }

  if (*r) {
    // Bridge is in use. Don't proceed any further.
    return true;
  }

  return DeleteIface(name).has_value();
}

bool SetupBridgeGateway(absl::string_view bridge_name,
                        absl::string_view ipaddr) {
  GatewayConfig config{false, false};
  auto gateway = absl::StrFormat("%s.1", ipaddr);
  auto netmask = "/24";

  if (Result<void> res = AddGateway(bridge_name, gateway, netmask);
      !res.has_value()) {
    LOG(ERROR) << "Failed to add gateway to bridge " << bridge_name << ": "
               << res.error().Message();
    return false;
  }

  config.has_gateway = true;

  if (!StartBridgeDnsmasq(bridge_name, ipaddr)) {
    CleanupBridgeGateway(bridge_name, ipaddr, config);
    return false;
  }

  return true;
}

void CleanupBridgeGateway(absl::string_view name, absl::string_view ipaddr,
                          const GatewayConfig& config) {
  auto gateway = absl::StrFormat("%s.1", ipaddr);
  auto netmask = "/24";

  if (config.has_dnsmasq) {
    StopDnsmasq(name);
  }

  if (config.has_gateway) {
    (void)DestroyGateway(name, gateway, netmask);
  }
}

bool StartDnsmasq(absl::string_view bridge_name, absl::string_view gateway,
                  absl::string_view dhcp_range) {
  Result<std::string> dnsmasq_path = DnsmasqPath();
  if (!dnsmasq_path.has_value()) {
    LOG(ERROR) << "Could not find dnsmasq binary: "
               << dnsmasq_path.error().Message();
    return false;
  }

  const Result<std::string> pid_file = DnsmasqPidFile(bridge_name);
  if (!pid_file.has_value()) {
    LOG(ERROR) << "Could not prepare the dnsmasq pid file: "
               << pid_file.error().Message();
    return false;
  }

  auto dns_servers = "8.8.8.8,8.8.4.4";
  auto dns6_servers = "2001:4860:4860::8888,2001:4860:4860::8844";

  return Execute(
             {*dnsmasq_path, "--port=0", "--strict-order",
              "--except-interface=lo",
              absl::StrCat("--interface=", bridge_name),
              absl::StrCat("--listen-address=", gateway), "--bind-interfaces",
              absl::StrCat("--dhcp-range=", dhcp_range),
              absl::StrCat("--dhcp-option=option:dns-server,", dns_servers),
              absl::StrCat("--dhcp-option=option6:dns-server,", dns6_servers),
              "--conf-file=", absl::StrCat("--pid-file=", *pid_file),
              "--leasefile-ro", "--dhcp-authoritative",
              "--dhcp-no-override"}) == 0;
}

bool StopDnsmasq(absl::string_view name) {
  LOG(INFO) << "stopping dnsmasq for interface: " << name;
  const std::optional<pid_t> pid = ReadDnsmasqPid(name);
  if (!pid.has_value()) {
    LOG(INFO) << "no dnsmasq of this user is running for " << name;
    return true;
  }

  const bool ret = kill(*pid, SIGTERM) == 0 || errno == ESRCH;
  if (ret) {
    for (int i = 0; i < 50 && ProcessAlive(*pid); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    LOG(INFO) << "dnsmasq for:" << name << "successfully stopped";
  } else {
    LOG(WARNING) << "Failed to stop dnsmasq for:" << name;
  }
  return ret;
}

Result<void> CreateEthernetBridgeIface(absl::string_view name,
                                       absl::string_view ipaddr) {
  auto exists = BridgeExists(name);
  if (exists.has_value() && *exists) {
    LOG(INFO) << "Bridge " << name << " exists already, reusing it.";
    // A reused bridge may have been left down or without its gateway address
    // (for example, after an interrupted setup or teardown).
    CF_EXPECTF(BringUpIface(name), "Failed to bring up bridge {}", name);
    CF_EXPECTF(AddGateway(name, absl::StrFormat("%s.1", ipaddr), "/24"),
               "Failed to add gateway to bridge {}", name);
    if (DnsmasqAlive(name)) {
      return {};
    }
    LOG(INFO) << "Restarting dnsmasq for bridge " << name;
    CF_EXPECTF(StartBridgeDnsmasq(name, ipaddr),
               "Failed to start dnsmasq for bridge {}", name);
    return {};
  }

  CF_EXPECTF(CreateBridge(name), "Failed to create bridge {}", name);
  absl::Cleanup destroy_bridge = [name]() { DestroyBridge(name); };

  StopDnsmasq(name);

  // A bridge that is down keeps enslaved ports disabled and forwards nothing.
  CF_EXPECTF(BringUpIface(name), "Failed to bring up bridge {}", name);
  CF_EXPECTF(SetupBridgeGateway(name, ipaddr),
             "Failed to set up gateway for bridge {}", name);

  std::move(destroy_bridge).Cancel();
  return {};
}

bool DestroyEthernetBridgeIface(absl::string_view name,
                                absl::string_view ipaddr) {
  const Result<bool> in_use = BridgeInUse(name);
  if (!in_use.has_value()) {
    LOG(ERROR) << "Failed to check if bridge " << name
               << " is in use: " << in_use.error();
    return false;
  }
  if (*in_use) {
    // Keep the bridge's gateway and dnsmasq.
    return true;
  }

  const GatewayConfig config{true, true};

  // Don't need to check if removing some part of the config failed, we need to
  // remove the entire interface, so just ignore any error until the end
  CleanupBridgeGateway(name, ipaddr, config);

  return DestroyBridge(name);
}

Result<std::string> DnsmasqPath() {
  static const absl::NoDestructor<std::string> dnsmasq_path(
      SearchForDnsmasq().value_or(""));

  CF_EXPECT(!dnsmasq_path->empty(), "could not find dnsmasq");
  return *dnsmasq_path;
}

}  // namespace cuttlefish
