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

#include <stdint.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "fmt/core.h"
#include "fmt/format.h"
#include "google/protobuf/text_format.h"
#include "json/config.h"
#include "json/reader.h"
#include "json/value.h"

#include "cuttlefish/common/libs/utils/device_type.h"
#include "cuttlefish/common/libs/utils/files.h"
#include "cuttlefish/common/libs/utils/flags_validator.h"
#include "cuttlefish/common/libs/utils/host_info.h"
#include "cuttlefish/host/commands/assemble_cvd/proto/guest_config.pb.h"
#include "cuttlefish/host/libs/config/ap_boot_flow.h"
#include "cuttlefish/host/libs/config/boot_flow.h"
#include "cuttlefish/host/libs/config/config_constants.h"
#include "cuttlefish/host/libs/config/cuttlefish_config.h"
#include "cuttlefish/host/libs/config/data_image_policy.h"
#include "cuttlefish/host/libs/config/external_network_mode.h"
#include "cuttlefish/host/libs/config/gpu_mode.h"
#include "cuttlefish/host/libs/config/guest_hwui_renderer.h"
#include "cuttlefish/host/libs/config/guest_renderer_preload.h"
#include "cuttlefish/host/libs/config/mte.h"
#include "cuttlefish/host/libs/config/vhost_user_rtc_clock.h"
#include "cuttlefish/host/libs/log_names/log_names.h"
#include "cuttlefish/result/result.h"

namespace cuttlefish {
namespace {

const char* kInstances = "instances";

std::string IdToName(const std::string& id) { return kCvdNamePrefix + id; }

}  // namespace

static constexpr char kInstanceDir[] = "instance_dir";
CuttlefishConfig::MutableInstanceSpecific::MutableInstanceSpecific(
    CuttlefishConfig* config, const std::string& id)
    : config_(config), id_(id) {
  // Legacy for acloud
  (*Dictionary())[kInstanceDir] = config_->InstancesPath(IdToName(id));
}

Json::Value* CuttlefishConfig::MutableInstanceSpecific::Dictionary() {
  return &(*config_->dictionary_)[kInstances][id_];
}

const Json::Value* CuttlefishConfig::InstanceSpecific::Dictionary() const {
  return &(*config_->dictionary_)[kInstances][id_];
}

std::string CuttlefishConfig::InstanceSpecific::instance_dir() const {
  return config_->InstancesPath(IdToName(id_));
}

std::string CuttlefishConfig::InstanceSpecific::instance_internal_dir() const {
  return PerInstancePath(kInternalDirName);
}

std::string CuttlefishConfig::InstanceSpecific::instance_uds_dir() const {
  return config_->InstancesUdsPath(IdToName(id_));
}

std::string CuttlefishConfig::InstanceSpecific::instance_internal_uds_dir()
    const {
  return PerInstanceUdsPath(kInternalDirName);
}

// TODO (b/163575714) add virtio console support to the bootloader so the
// virtio console path for the console device can be taken again. When that
// happens, this function can be deleted along with all the code paths it
// forces.
bool CuttlefishConfig::InstanceSpecific::use_bootloader() const {
  return true;
};

// vectorized and moved system image files into instance specific
static constexpr char kImagesDir[] = "images_dir";
std::string CuttlefishConfig::InstanceSpecific::images_dir() const {
  return (*Dictionary())[kImagesDir].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_images_dir(
    const std::string& dir) {
  (*Dictionary())[kImagesDir] = dir;
}
static constexpr char kInitBootImage[] = "init_boot_image";
std::string CuttlefishConfig::InstanceSpecific::init_boot_image() const {
  return (*Dictionary())[kInitBootImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_init_boot_image(
    const std::string& init_boot_image) {
  (*Dictionary())[kInitBootImage] = init_boot_image;
}
static constexpr char kDataImage[] = "data_image";
std::string CuttlefishConfig::InstanceSpecific::data_image() const {
  return (*Dictionary())[kDataImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_data_image(
    const std::string& data_image) {
  (*Dictionary())[kDataImage] = data_image;
}
static constexpr char kNewDataImage[] = "new_data_image";
std::string CuttlefishConfig::InstanceSpecific::new_data_image() const {
  return (*Dictionary())[kNewDataImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_new_data_image(
    const std::string& new_data_image) {
  (*Dictionary())[kNewDataImage] = new_data_image;
}
static constexpr char kSuperImage[] = "super_image";
std::string CuttlefishConfig::InstanceSpecific::super_image() const {
  return (*Dictionary())[kSuperImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_super_image(
    const std::string& super_image) {
  (*Dictionary())[kSuperImage] = super_image;
}
static constexpr char kNewSuperImage[] = "new_super_image";
std::string CuttlefishConfig::InstanceSpecific::new_super_image() const {
  return (*Dictionary())[kNewSuperImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_new_super_image(
    const std::string& super_image) {
  (*Dictionary())[kNewSuperImage] = super_image;
}
static constexpr char kVendorBootImage[] = "vendor_boot_image";
std::string CuttlefishConfig::InstanceSpecific::vendor_boot_image() const {
  return (*Dictionary())[kVendorBootImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vendor_boot_image(
    const std::string& vendor_boot_image) {
  (*Dictionary())[kVendorBootImage] = vendor_boot_image;
}
static constexpr char kNewVendorBootImage[] = "new_vendor_boot_image";
std::string CuttlefishConfig::InstanceSpecific::new_vendor_boot_image() const {
  return (*Dictionary())[kNewVendorBootImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_new_vendor_boot_image(
    const std::string& new_vendor_boot_image) {
  (*Dictionary())[kNewVendorBootImage] = new_vendor_boot_image;
}
static constexpr char kVbmetaImage[] = "vbmeta_image";
std::string CuttlefishConfig::InstanceSpecific::vbmeta_image() const {
  return (*Dictionary())[kVbmetaImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vbmeta_image(
    const std::string& vbmeta_image) {
  (*Dictionary())[kVbmetaImage] = vbmeta_image;
}
static constexpr char kNewVbmetaImage[] = "new_vbmeta_image";
std::string CuttlefishConfig::InstanceSpecific::new_vbmeta_image() const {
  return (*Dictionary())[kNewVbmetaImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_new_vbmeta_image(
    const std::string& new_vbmeta_image) {
  (*Dictionary())[kNewVbmetaImage] = new_vbmeta_image;
}
static constexpr char kVbmetaSystemImage[] = "vbmeta_system_image";
std::string CuttlefishConfig::InstanceSpecific::vbmeta_system_image() const {
  return (*Dictionary())[kVbmetaSystemImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vbmeta_system_image(
    const std::string& vbmeta_system_image) {
  (*Dictionary())[kVbmetaSystemImage] = vbmeta_system_image;
}
static constexpr char kVbmetaVendorDlkmImage[] = "vbmeta_vendor_dlkm_image";
std::string CuttlefishConfig::InstanceSpecific::vbmeta_vendor_dlkm_image()
    const {
  return (*Dictionary())[kVbmetaVendorDlkmImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vbmeta_vendor_dlkm_image(
    const std::string& image) {
  (*Dictionary())[kVbmetaVendorDlkmImage] = image;
}
static constexpr char kNewVbmetaVendorDlkmImage[] =
    "new_vbmeta_vendor_dlkm_image";
std::string CuttlefishConfig::InstanceSpecific::new_vbmeta_vendor_dlkm_image()
    const {
  return (*Dictionary())[kNewVbmetaVendorDlkmImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_new_vbmeta_vendor_dlkm_image(const std::string& image) {
  (*Dictionary())[kNewVbmetaVendorDlkmImage] = image;
}
static constexpr char kVbmetaSystemDlkmImage[] = "vbmeta_system_dlkm_image";
std::string CuttlefishConfig::InstanceSpecific::vbmeta_system_dlkm_image()
    const {
  return (*Dictionary())[kVbmetaSystemDlkmImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vbmeta_system_dlkm_image(
    const std::string& image) {
  (*Dictionary())[kVbmetaSystemDlkmImage] = image;
}
static constexpr char kNewVbmetaSystemDlkmImage[] =
    "new_vbmeta_system_dlkm_image";
std::string CuttlefishConfig::InstanceSpecific::new_vbmeta_system_dlkm_image()
    const {
  return (*Dictionary())[kNewVbmetaSystemDlkmImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_new_vbmeta_system_dlkm_image(const std::string& image) {
  (*Dictionary())[kNewVbmetaSystemDlkmImage] = image;
}
static constexpr char kAndroidEspImage[] = "android_esp_image";
std::string CuttlefishConfig::InstanceSpecific::android_esp_image() const {
  return (*Dictionary())[kAndroidEspImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_android_esp_image(
    const std::string& android_esp_image) {
  (*Dictionary())[kAndroidEspImage] = android_esp_image;
}
static constexpr char kOtherosEspImage[] = "otheros_esp_image";
std::string CuttlefishConfig::InstanceSpecific::otheros_esp_image() const {
  return (*Dictionary())[kOtherosEspImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_otheros_esp_image(
    const std::string& otheros_esp_image) {
  (*Dictionary())[kOtherosEspImage] = otheros_esp_image;
}
static constexpr char kAndroidEfiLoader[] = "android_efi_loader";
std::string CuttlefishConfig::InstanceSpecific::android_efi_loader() const {
  return (*Dictionary())[kAndroidEfiLoader].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_android_efi_loader(
    const std::string& android_efi_loader) {
  (*Dictionary())[kAndroidEfiLoader] = android_efi_loader;
}
static constexpr char kChromeOsDisk[] = "chromeos_disk";
std::string CuttlefishConfig::InstanceSpecific::chromeos_disk() const {
  return (*Dictionary())[kChromeOsDisk].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_chromeos_disk(
    const std::string& chromeos_disk) {
  (*Dictionary())[kChromeOsDisk] = chromeos_disk;
}
static constexpr char kChromeOsKernelPath[] = "chromeos_kernel_path";
std::string CuttlefishConfig::InstanceSpecific::chromeos_kernel_path() const {
  return (*Dictionary())[kChromeOsKernelPath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_chromeos_kernel_path(
    const std::string& chromeos_kernel_path) {
  (*Dictionary())[kChromeOsKernelPath] = chromeos_kernel_path;
}
static constexpr char kChromeOsRootImage[] = "chromeos_root_image";
std::string CuttlefishConfig::InstanceSpecific::chromeos_root_image() const {
  return (*Dictionary())[kChromeOsRootImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_chromeos_root_image(
    const std::string& chromeos_root_image) {
  (*Dictionary())[kChromeOsRootImage] = chromeos_root_image;
}
static constexpr char kLinuxKernelPath[] = "linux_kernel_path";
std::string CuttlefishConfig::InstanceSpecific::linux_kernel_path() const {
  return (*Dictionary())[kLinuxKernelPath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_linux_kernel_path(
    const std::string& linux_kernel_path) {
  (*Dictionary())[kLinuxKernelPath] = linux_kernel_path;
}
static constexpr char kLinuxInitramfsPath[] = "linux_initramfs_path";
std::string CuttlefishConfig::InstanceSpecific::linux_initramfs_path() const {
  return (*Dictionary())[kLinuxInitramfsPath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_linux_initramfs_path(
    const std::string& linux_initramfs_path) {
  (*Dictionary())[kLinuxInitramfsPath] = linux_initramfs_path;
}
static constexpr char kLinuxRootImage[] = "linux_root_image";
std::string CuttlefishConfig::InstanceSpecific::linux_root_image() const {
  return (*Dictionary())[kLinuxRootImage].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_linux_root_image(
    const std::string& linux_root_image) {
  (*Dictionary())[kLinuxRootImage] = linux_root_image;
}
static constexpr char kFuchsiaZedbootPath[] = "fuchsia_zedboot_path";
void CuttlefishConfig::MutableInstanceSpecific::set_fuchsia_zedboot_path(
    const std::string& fuchsia_zedboot_path) {
  (*Dictionary())[kFuchsiaZedbootPath] = fuchsia_zedboot_path;
}
std::string CuttlefishConfig::InstanceSpecific::fuchsia_zedboot_path() const {
  return (*Dictionary())[kFuchsiaZedbootPath].asString();
}
static constexpr char kFuchsiaMultibootBinPath[] = "multiboot_bin_path";
void CuttlefishConfig::MutableInstanceSpecific::set_fuchsia_multiboot_bin_path(
    const std::string& fuchsia_multiboot_bin_path) {
  (*Dictionary())[kFuchsiaMultibootBinPath] = fuchsia_multiboot_bin_path;
}
std::string CuttlefishConfig::InstanceSpecific::fuchsia_multiboot_bin_path()
    const {
  return (*Dictionary())[kFuchsiaMultibootBinPath].asString();
}
static constexpr char kFuchsiaRootImage[] = "fuchsia_root_image";
void CuttlefishConfig::MutableInstanceSpecific::set_fuchsia_root_image(
    const std::string& fuchsia_root_image) {
  (*Dictionary())[kFuchsiaRootImage] = fuchsia_root_image;
}
std::string CuttlefishConfig::InstanceSpecific::fuchsia_root_image() const {
  return (*Dictionary())[kFuchsiaRootImage].asString();
}
static constexpr char kCustomPartitionPath[] = "custom_partition_path";
void CuttlefishConfig::MutableInstanceSpecific::set_custom_partition_path(
    const std::string& custom_partition_path) {
  (*Dictionary())[kCustomPartitionPath] = custom_partition_path;
}
std::string CuttlefishConfig::InstanceSpecific::custom_partition_path() const {
  return (*Dictionary())[kCustomPartitionPath].asString();
}
static constexpr char kBlankSdcardImageMb[] = "blank_sdcard_image_mb";
int CuttlefishConfig::InstanceSpecific::blank_sdcard_image_mb() const {
  return (*Dictionary())[kBlankSdcardImageMb].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_blank_sdcard_image_mb(
    int blank_sdcard_image_mb) {
  (*Dictionary())[kBlankSdcardImageMb] = blank_sdcard_image_mb;
}
static constexpr char kBootloader[] = "bootloader";
std::string CuttlefishConfig::InstanceSpecific::bootloader() const {
  return (*Dictionary())[kBootloader].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_bootloader(
    const std::string& bootloader) {
  (*Dictionary())[kBootloader] = bootloader;
}
static constexpr char kInitramfsPath[] = "initramfs_path";
std::string CuttlefishConfig::InstanceSpecific::initramfs_path() const {
  return (*Dictionary())[kInitramfsPath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_initramfs_path(
    const std::string& initramfs_path) {
  (*Dictionary())[kInitramfsPath] = initramfs_path;
}
static constexpr char kKernelPath[] = "kernel_path";
std::string CuttlefishConfig::InstanceSpecific::kernel_path() const {
  return (*Dictionary())[kKernelPath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_kernel_path(
    const std::string& kernel_path) {
  (*Dictionary())[kKernelPath] = kernel_path;
}
static constexpr char kVvmtruststorePath[] = "vvmtruststore_path";
void CuttlefishConfig::MutableInstanceSpecific::set_vvmtruststore_path(
    const std::string& vvmtruststore_path) {
  (*Dictionary())[kVvmtruststorePath] = vvmtruststore_path;
}
std::string CuttlefishConfig::InstanceSpecific::vvmtruststore_path() const {
  return (*Dictionary())[kVvmtruststorePath].asString();
}
// end of system image files

static constexpr char kDefaultTargetZip[] = "default_target_zip";
std::string CuttlefishConfig::InstanceSpecific::default_target_zip() const {
  return (*Dictionary())[kDefaultTargetZip].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_default_target_zip(
    const std::string& default_target_zip) {
  (*Dictionary())[kDefaultTargetZip] = default_target_zip;
}
static constexpr char kSystemTargetZip[] = "system_target_zip";
std::string CuttlefishConfig::InstanceSpecific::system_target_zip() const {
  return (*Dictionary())[kSystemTargetZip].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_system_target_zip(
    const std::string& system_target_zip) {
  (*Dictionary())[kSystemTargetZip] = system_target_zip;
}

static constexpr char kSerialNumber[] = "serial_number";
std::string CuttlefishConfig::InstanceSpecific::serial_number() const {
  return (*Dictionary())[kSerialNumber].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_serial_number(
    const std::string& serial_number) {
  (*Dictionary())[kSerialNumber] = serial_number;
}

int CuttlefishConfig::InstanceSpecific::index() const {
  int instance_index = 0;
  for (const auto& i : config_->Instances()) {
    if (i.serial_number() == serial_number()) {
      break;
    }
    instance_index++;
  }
  return instance_index;
}

static constexpr char kVirtualDiskPaths[] = "virtual_disk_paths";
std::vector<std::string>
CuttlefishConfig::InstanceSpecific::virtual_disk_paths() const {
  std::vector<std::string> virtual_disks;
  auto virtual_disks_json_obj = (*Dictionary())[kVirtualDiskPaths];
  for (const auto& disk : virtual_disks_json_obj) {
    virtual_disks.push_back(disk.asString());
  }
  return virtual_disks;
}
void CuttlefishConfig::MutableInstanceSpecific::set_virtual_disk_paths(
    const std::vector<std::string>& virtual_disk_paths) {
  Json::Value virtual_disks_json_obj(Json::arrayValue);
  for (const auto& arg : virtual_disk_paths) {
    virtual_disks_json_obj.append(arg);
  }
  (*Dictionary())[kVirtualDiskPaths] = virtual_disks_json_obj;
}

static constexpr char kGuestAndroidVersion[] = "guest_android_version";
std::string CuttlefishConfig::InstanceSpecific::guest_android_version() const {
  return (*Dictionary())[kGuestAndroidVersion].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_guest_android_version(
    const std::string& guest_android_version) {
  (*Dictionary())[kGuestAndroidVersion] = guest_android_version;
}

static constexpr char kBootconfigSupported[] = "bootconfig_supported";
bool CuttlefishConfig::InstanceSpecific::bootconfig_supported() const {
  return (*Dictionary())[kBootconfigSupported].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_bootconfig_supported(
    bool bootconfig_supported) {
  (*Dictionary())[kBootconfigSupported] = bootconfig_supported;
}

static constexpr char kFilenameEncryptionMode[] = "filename_encryption_mode";
std::string CuttlefishConfig::InstanceSpecific::filename_encryption_mode()
    const {
  return (*Dictionary())[kFilenameEncryptionMode].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_filename_encryption_mode(
    const std::string& filename_encryption_mode) {
  auto fmt = filename_encryption_mode;
  std::transform(fmt.begin(), fmt.end(), fmt.begin(), ::tolower);
  (*Dictionary())[kFilenameEncryptionMode] = fmt;
}

static constexpr char kExternalNetworkMode[] = "external_network_mode";
ExternalNetworkMode CuttlefishConfig::InstanceSpecific::external_network_mode()
    const {
  auto str = (*Dictionary())[kExternalNetworkMode].asString();
  return ParseExternalNetworkMode(str).value_or(ExternalNetworkMode::kUnknown);
}
void CuttlefishConfig::MutableInstanceSpecific::set_external_network_mode(
    ExternalNetworkMode mode) {
  (*Dictionary())[kExternalNetworkMode] = fmt::format("{}", mode);
}

static constexpr char kGnssGrpcProxyServerPort[] =
    "gnss_grpc_proxy_server_port";
int CuttlefishConfig::InstanceSpecific::gnss_grpc_proxy_server_port() const {
  return (*Dictionary())[kGnssGrpcProxyServerPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gnss_grpc_proxy_server_port(
    int gnss_grpc_proxy_server_port) {
  (*Dictionary())[kGnssGrpcProxyServerPort] = gnss_grpc_proxy_server_port;
}

static constexpr char kGnssFilePath[] = "gnss_file_path";
std::string CuttlefishConfig::InstanceSpecific::gnss_file_path() const {
  return (*Dictionary())[kGnssFilePath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gnss_file_path(
    const std::string& gnss_file_path) {
  (*Dictionary())[kGnssFilePath] = gnss_file_path;
}

static constexpr char kFixedLocationFilePath[] = "fixed_location_file_path";
std::string CuttlefishConfig::InstanceSpecific::fixed_location_file_path()
    const {
  return (*Dictionary())[kFixedLocationFilePath].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_fixed_location_file_path(
    const std::string& fixed_location_file_path) {
  (*Dictionary())[kFixedLocationFilePath] = fixed_location_file_path;
}

static constexpr char kGem5BinaryDir[] = "gem5_binary_dir";
std::string CuttlefishConfig::InstanceSpecific::gem5_binary_dir() const {
  return (*Dictionary())[kGem5BinaryDir].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gem5_binary_dir(
    const std::string& gem5_binary_dir) {
  (*Dictionary())[kGem5BinaryDir] = gem5_binary_dir;
}

static constexpr char kGem5CheckpointDir[] = "gem5_checkpoint_dir";
std::string CuttlefishConfig::InstanceSpecific::gem5_checkpoint_dir() const {
  return (*Dictionary())[kGem5CheckpointDir].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gem5_checkpoint_dir(
    const std::string& gem5_checkpoint_dir) {
  (*Dictionary())[kGem5CheckpointDir] = gem5_checkpoint_dir;
}

static constexpr char kKgdb[] = "kgdb";
void CuttlefishConfig::MutableInstanceSpecific::set_kgdb(bool kgdb) {
  (*Dictionary())[kKgdb] = kgdb;
}
bool CuttlefishConfig::InstanceSpecific::kgdb() const {
  return (*Dictionary())[kKgdb].asBool();
}

static constexpr char kCpus[] = "cpus";
void CuttlefishConfig::MutableInstanceSpecific::set_cpus(int cpus) {
  (*Dictionary())[kCpus] = cpus;
}
int CuttlefishConfig::InstanceSpecific::cpus() const {
  return (*Dictionary())[kCpus].asInt();
}

static constexpr char kVcpuInfo[] = "vcpu_config_path";
void CuttlefishConfig::MutableInstanceSpecific::set_vcpu_config_path(
    const std::string& vcpu_config_path) {
  (*Dictionary())[kVcpuInfo] = vcpu_config_path;
}
std::string CuttlefishConfig::InstanceSpecific::vcpu_config_path() const {
  return (*Dictionary())[kVcpuInfo].asString();
}

static constexpr char kDataPolicy[] = "data_policy";
void CuttlefishConfig::MutableInstanceSpecific::set_data_policy(
    DataImagePolicy data_policy) {
  (*Dictionary())[kDataPolicy] = DataImagePolicyString(data_policy);
}
DataImagePolicy CuttlefishConfig::InstanceSpecific::data_policy() const {
  return DataImagePolicyFromString((*Dictionary())[kDataPolicy].asString());
}

static constexpr char kBlankDataImageMb[] = "blank_data_image_mb";
void CuttlefishConfig::MutableInstanceSpecific::set_blank_data_image_mb(
    int blank_data_image_mb) {
  (*Dictionary())[kBlankDataImageMb] = blank_data_image_mb;
}
int CuttlefishConfig::InstanceSpecific::blank_data_image_mb() const {
  return (*Dictionary())[kBlankDataImageMb].asInt();
}

static constexpr char kGdbPort[] = "gdb_port";
void CuttlefishConfig::MutableInstanceSpecific::set_gdb_port(int port) {
  (*Dictionary())[kGdbPort] = port;
}
int CuttlefishConfig::InstanceSpecific::gdb_port() const {
  return (*Dictionary())[kGdbPort].asInt();
}

static constexpr char kMemoryMb[] = "memory_mb";
int CuttlefishConfig::InstanceSpecific::memory_mb() const {
  return (*Dictionary())[kMemoryMb].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_memory_mb(int memory_mb) {
  (*Dictionary())[kMemoryMb] = memory_mb;
}

static constexpr char kDdrMemMb[] = "ddr_mem_mb";
int CuttlefishConfig::InstanceSpecific::ddr_mem_mb() const {
  return (*Dictionary())[kDdrMemMb].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_ddr_mem_mb(int ddr_mem_mb) {
  (*Dictionary())[kDdrMemMb] = ddr_mem_mb;
}

static constexpr char kSetupWizardMode[] = "setupwizard_mode";
std::string CuttlefishConfig::InstanceSpecific::setupwizard_mode() const {
  return (*Dictionary())[kSetupWizardMode].asString();
}
Result<void> CuttlefishConfig::MutableInstanceSpecific::set_setupwizard_mode(
    const std::string& mode) {
  CF_EXPECT(ValidateSetupWizardMode(mode),
            "setupwizard_mode flag has invalid value: " << mode);
  (*Dictionary())[kSetupWizardMode] = mode;
  return {};
}

static constexpr char kUserdataFormat[] = "userdata_format";
std::string CuttlefishConfig::InstanceSpecific::userdata_format() const {
  return (*Dictionary())[kUserdataFormat].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_userdata_format(
    const std::string& userdata_format) {
  auto fmt = userdata_format;
  std::transform(fmt.begin(), fmt.end(), fmt.begin(), ::tolower);
  (*Dictionary())[kUserdataFormat] = fmt;
}

static constexpr char kGuestEnforceSecurity[] = "guest_enforce_security";
void CuttlefishConfig::MutableInstanceSpecific::set_guest_enforce_security(
    bool guest_enforce_security) {
  (*Dictionary())[kGuestEnforceSecurity] = guest_enforce_security;
}
bool CuttlefishConfig::InstanceSpecific::guest_enforce_security() const {
  return (*Dictionary())[kGuestEnforceSecurity].asBool();
}

static constexpr char kUseSdcard[] = "use_sdcard";
void CuttlefishConfig::MutableInstanceSpecific::set_use_sdcard(
    bool use_sdcard) {
  (*Dictionary())[kUseSdcard] = use_sdcard;
}
bool CuttlefishConfig::InstanceSpecific::use_sdcard() const {
  return (*Dictionary())[kUseSdcard].asBool();
}

static constexpr char kPauseInBootloader[] = "pause_in_bootloader";
void CuttlefishConfig::MutableInstanceSpecific::set_pause_in_bootloader(
    bool pause_in_bootloader) {
  (*Dictionary())[kPauseInBootloader] = pause_in_bootloader;
}
bool CuttlefishConfig::InstanceSpecific::pause_in_bootloader() const {
  return (*Dictionary())[kPauseInBootloader].asBool();
}

static constexpr char kRunAsDaemon[] = "run_as_daemon";
bool CuttlefishConfig::InstanceSpecific::run_as_daemon() const {
  return (*Dictionary())[kRunAsDaemon].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_run_as_daemon(
    bool run_as_daemon) {
  (*Dictionary())[kRunAsDaemon] = run_as_daemon;
}

static constexpr char kEnableMinimalMode[] = "enable_minimal_mode";
bool CuttlefishConfig::InstanceSpecific::enable_minimal_mode() const {
  return (*Dictionary())[kEnableMinimalMode].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_enable_minimal_mode(
    bool enable_minimal_mode) {
  (*Dictionary())[kEnableMinimalMode] = enable_minimal_mode;
}

static constexpr char kRunModemSimulator[] = "enable_modem_simulator";
bool CuttlefishConfig::InstanceSpecific::enable_modem_simulator() const {
  return (*Dictionary())[kRunModemSimulator].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_enable_modem_simulator(
    bool enable_modem_simulator) {
  (*Dictionary())[kRunModemSimulator] = enable_modem_simulator;
}

static constexpr char kModemSimulatorInstanceNumber[] =
    "modem_simulator_instance_number";
void CuttlefishConfig::MutableInstanceSpecific::
    set_modem_simulator_instance_number(int instance_number) {
  (*Dictionary())[kModemSimulatorInstanceNumber] = instance_number;
}
int CuttlefishConfig::InstanceSpecific::modem_simulator_instance_number()
    const {
  return (*Dictionary())[kModemSimulatorInstanceNumber].asInt();
}

static constexpr char kModemSimulatorSimType[] = "modem_simulator_sim_type";
void CuttlefishConfig::MutableInstanceSpecific::set_modem_simulator_sim_type(
    int sim_type) {
  (*Dictionary())[kModemSimulatorSimType] = sim_type;
}
int CuttlefishConfig::InstanceSpecific::modem_simulator_sim_type() const {
  return (*Dictionary())[kModemSimulatorSimType].asInt();
}

static constexpr char kGpuMode[] = "gpu_mode";
GpuMode CuttlefishConfig::InstanceSpecific::gpu_mode() const {
  Result<GpuMode> gpu_mode_result =
      GpuModeFromString((*Dictionary())[kGpuMode].asString());
  // The value should be already be validated via `set_gpu_mode` and is only a
  // string internally.  No need for a `Result` on every getter call
  CHECK(gpu_mode_result.has_value());
  return *gpu_mode_result;
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_mode(GpuMode mode) {
  (*Dictionary())[kGpuMode] = GpuModeString(mode);
}

static constexpr char kGpuModeCandidates[] = "gpu_mode_candidates";
std::vector<GpuMode> CuttlefishConfig::InstanceSpecific::gpu_mode_candidates()
    const {
  auto json_candidates = (*Dictionary())[kGpuModeCandidates];
  CHECK(json_candidates.isArray())
      << "Unexpected type for 'gpu_mode_candidates'.";

  std::vector<GpuMode> candidates;

  for (auto& json_candidate : json_candidates) {
    CHECK(json_candidate.isString())
        << "Unexpected type for 'gpu_mode_candidate'.";
    Result<GpuMode> candidate = GpuModeFromString(json_candidate.asString());
    CHECK(candidate.has_value());
    candidates.push_back(*candidate);
  }
  return candidates;
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_mode_candidates(
    const std::vector<GpuMode>& candidates) {
  Json::Value json_candidates(Json::arrayValue);
  for (GpuMode candidate : candidates) {
    json_candidates.append(Json::Value(GpuModeString(candidate)));
  }
  (*Dictionary())[kGpuModeCandidates] = json_candidates;
}

static constexpr char kGpuAngleFeatureOverridesEnabled[] =
    "gpu_angle_feature_overrides_enabled";
std::string
CuttlefishConfig::InstanceSpecific::gpu_angle_feature_overrides_enabled()
    const {
  return (*Dictionary())[kGpuAngleFeatureOverridesEnabled].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_gpu_angle_feature_overrides_enabled(const std::string& overrides) {
  (*Dictionary())[kGpuAngleFeatureOverridesEnabled] = overrides;
}

static constexpr char kGpuAngleFeatureOverridesDisabled[] =
    "gpu_angle_feature_overrides_disabled";
std::string
CuttlefishConfig::InstanceSpecific::gpu_angle_feature_overrides_disabled()
    const {
  return (*Dictionary())[kGpuAngleFeatureOverridesDisabled].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_gpu_angle_feature_overrides_disabled(const std::string& overrides) {
  (*Dictionary())[kGpuAngleFeatureOverridesDisabled] = overrides;
}

static constexpr char kGpuCaptureBinary[] = "gpu_capture_binary";
std::string CuttlefishConfig::InstanceSpecific::gpu_capture_binary() const {
  return (*Dictionary())[kGpuCaptureBinary].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_capture_binary(
    const std::string& name) {
  (*Dictionary())[kGpuCaptureBinary] = name;
}

static constexpr char kGpuGfxstreamTransport[] = "gpu_gfxstream_transport";
std::string CuttlefishConfig::InstanceSpecific::gpu_gfxstream_transport()
    const {
  return (*Dictionary())[kGpuGfxstreamTransport].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_gfxstream_transport(
    const std::string& transport) {
  (*Dictionary())[kGpuGfxstreamTransport] = transport;
}

static constexpr char kGpuRendererFeatures[] = "gpu_renderer_features";
std::string CuttlefishConfig::InstanceSpecific::gpu_renderer_features() const {
  return (*Dictionary())[kGpuRendererFeatures].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_renderer_features(
    const std::string& features) {
  (*Dictionary())[kGpuRendererFeatures] = features;
}

static constexpr char kGpuContextTypes[] = "gpu_context_types";
std::string CuttlefishConfig::InstanceSpecific::gpu_context_types() const {
  return (*Dictionary())[kGpuContextTypes].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gpu_context_types(
    const std::string& context_types) {
  (*Dictionary())[kGpuContextTypes] = context_types;
}

static constexpr char kGuestHwuiRenderer[] = "guest_hwui_renderer";
GuestHwuiRenderer CuttlefishConfig::InstanceSpecific::guest_hwui_renderer()
    const {
  auto str = (*Dictionary())[kGuestHwuiRenderer].asString();
  return ParseGuestHwuiRenderer(str).value_or(GuestHwuiRenderer::kUnknown);
}
void CuttlefishConfig::MutableInstanceSpecific::set_guest_hwui_renderer(
    GuestHwuiRenderer renderer) {
  (*Dictionary())[kGuestHwuiRenderer] = ToString(renderer);
}

static constexpr char kGuestRendererPreload[] = "guest_renderer_preload";
GuestRendererPreload
CuttlefishConfig::InstanceSpecific::guest_renderer_preload() const {
  auto str = (*Dictionary())[kGuestRendererPreload].asString();
  return ParseGuestRendererPreload(str).value_or(GuestRendererPreload::kAuto);
}
void CuttlefishConfig::MutableInstanceSpecific::set_guest_renderer_preload(
    GuestRendererPreload preload) {
  (*Dictionary())[kGuestRendererPreload] = ToString(preload);
}

static constexpr char kVulkanDriver[] = "guest_vulkan_driver";
std::string CuttlefishConfig::InstanceSpecific::guest_vulkan_driver() const {
  return (*Dictionary())[kVulkanDriver].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_guest_vulkan_driver(
    const std::string& driver) {
  (*Dictionary())[kVulkanDriver] = driver;
}

static constexpr char kGuestUsesBgraFramebuffers[] =
    "guest_uses_bgra_framebuffers";
bool CuttlefishConfig::InstanceSpecific::guest_uses_bgra_framebuffers() const {
  return (*Dictionary())[kGuestUsesBgraFramebuffers].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_guest_uses_bgra_framebuffers(bool uses_bgra) {
  (*Dictionary())[kGuestUsesBgraFramebuffers] = uses_bgra;
}

static constexpr char kGuestSupportsCrossDomainSharableQueryRing[] =
    "guest_supports_cross_domain_sharable_query_ring";
bool CuttlefishConfig::InstanceSpecific::
    guest_supports_cross_domain_sharable_query_ring() const {
  return (*Dictionary())[kGuestSupportsCrossDomainSharableQueryRing].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_guest_supports_cross_domain_sharable_query_ring(bool supported) {
  (*Dictionary())[kGuestSupportsCrossDomainSharableQueryRing] = supported;
}

static constexpr char kRestartSubprocesses[] = "restart_subprocesses";
bool CuttlefishConfig::InstanceSpecific::restart_subprocesses() const {
  return (*Dictionary())[kRestartSubprocesses].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_restart_subprocesses(
    bool restart_subprocesses) {
  (*Dictionary())[kRestartSubprocesses] = restart_subprocesses;
}

static constexpr char kHWComposer[] = "hwcomposer";
std::string CuttlefishConfig::InstanceSpecific::hwcomposer() const {
  return (*Dictionary())[kHWComposer].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_hwcomposer(
    const std::string& name) {
  (*Dictionary())[kHWComposer] = name;
}

static constexpr char kEnableGpuUdmabuf[] = "enable_gpu_udmabuf";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gpu_udmabuf(
    const bool enable_gpu_udmabuf) {
  (*Dictionary())[kEnableGpuUdmabuf] = enable_gpu_udmabuf;
}
bool CuttlefishConfig::InstanceSpecific::enable_gpu_udmabuf() const {
  return (*Dictionary())[kEnableGpuUdmabuf].asBool();
}

static constexpr char kEnableGpuVhostUser[] = "enable_gpu_vhost_user";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gpu_vhost_user(
    const bool enable_gpu_vhost_user) {
  (*Dictionary())[kEnableGpuVhostUser] = enable_gpu_vhost_user;
}
bool CuttlefishConfig::InstanceSpecific::enable_gpu_vhost_user() const {
  return (*Dictionary())[kEnableGpuVhostUser].asBool();
}

static constexpr char kEnableGpuExternalBlob[] = "enable_gpu_external_blob";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gpu_external_blob(
    const bool enable_gpu_external_blob) {
  (*Dictionary())[kEnableGpuExternalBlob] = enable_gpu_external_blob;
}
bool CuttlefishConfig::InstanceSpecific::enable_gpu_external_blob() const {
  return (*Dictionary())[kEnableGpuExternalBlob].asBool();
}

static constexpr char kEnableGpuSystemBlob[] = "enable_gpu_system_blob";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gpu_system_blob(
    const bool enable_gpu_system_blob) {
  (*Dictionary())[kEnableGpuSystemBlob] = enable_gpu_system_blob;
}
bool CuttlefishConfig::InstanceSpecific::enable_gpu_system_blob() const {
  return (*Dictionary())[kEnableGpuSystemBlob].asBool();
}

static constexpr char kHasVulkanGfxstreamApex[] = "has_vulkan_gfxstream_apex";
void CuttlefishConfig::MutableInstanceSpecific::set_has_vulkan_gfxstream_apex(
    const bool has_apex) {
  (*Dictionary())[kHasVulkanGfxstreamApex] = has_apex;
}
bool CuttlefishConfig::InstanceSpecific::has_vulkan_gfxstream_apex() const {
  return (*Dictionary())[kHasVulkanGfxstreamApex].asBool();
}

static constexpr char kHasVulkanLavapipeApex[] = "has_vulkan_lavapipe_apex";
void CuttlefishConfig::MutableInstanceSpecific::set_has_vulkan_lavapipe_apex(
    const bool has_apex) {
  (*Dictionary())[kHasVulkanLavapipeApex] = has_apex;
}
bool CuttlefishConfig::InstanceSpecific::has_vulkan_lavapipe_apex() const {
  return (*Dictionary())[kHasVulkanLavapipeApex].asBool();
}

static constexpr char kHasVulkanSwiftshaderApex[] =
    "has_vulkan_swiftshader_apex";
void CuttlefishConfig::MutableInstanceSpecific::set_has_vulkan_swiftshader_apex(
    const bool has_apex) {
  (*Dictionary())[kHasVulkanSwiftshaderApex] = has_apex;
}
bool CuttlefishConfig::InstanceSpecific::has_vulkan_swiftshader_apex() const {
  return (*Dictionary())[kHasVulkanSwiftshaderApex].asBool();
}

static constexpr char kHasVulkanVenusApex[] = "has_vulkan_venus_apex";
void CuttlefishConfig::MutableInstanceSpecific::set_has_vulkan_venus_apex(
    const bool has_apex) {
  (*Dictionary())[kHasVulkanVenusApex] = has_apex;
}
bool CuttlefishConfig::InstanceSpecific::has_vulkan_venus_apex() const {
  return (*Dictionary())[kHasVulkanVenusApex].asBool();
}

static constexpr char kEnableAudio[] = "enable_audio";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_audio(bool enable) {
  (*Dictionary())[kEnableAudio] = enable;
}
bool CuttlefishConfig::InstanceSpecific::enable_audio() const {
  return (*Dictionary())[kEnableAudio].asBool();
}

static constexpr char kEnableMouse[] = "enable_mouse";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_mouse(bool enable) {
  (*Dictionary())[kEnableMouse] = enable;
}
bool CuttlefishConfig::InstanceSpecific::enable_mouse() const {
  return (*Dictionary())[kEnableMouse].asBool();
}

static constexpr char kEnableGamepad[] = "enable_gamepad";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gamepad(
    bool enable) {
  (*Dictionary())[kEnableGamepad] = enable;
}
bool CuttlefishConfig::InstanceSpecific::enable_gamepad() const {
  return (*Dictionary())[kEnableGamepad].asBool();
}

static constexpr char kEnableDisplayServer[] = "enable_display_server";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_display_server(
    bool enable) {
  (*Dictionary())[kEnableDisplayServer] = enable;
}
bool CuttlefishConfig::InstanceSpecific::enable_display_server() const {
  return (*Dictionary())[kEnableDisplayServer].asBool();
}

static constexpr char kCustomKeyboardConfig[] = "custom_keyboard_config";
void CuttlefishConfig::MutableInstanceSpecific::set_custom_keyboard_config(
    const std::string& custom_keyboard_config_json_path) {
  (*Dictionary())[kCustomKeyboardConfig] = custom_keyboard_config_json_path;
}
std::optional<std::string>
CuttlefishConfig::InstanceSpecific::custom_keyboard_config() const {
  auto value = (*Dictionary())[kCustomKeyboardConfig];
  if (value.isNull()) {
    return std::nullopt;
  }
  return value.asString();
}

static constexpr char kDomkeyMappingConfig[] = "domkey_mapping_config";
void CuttlefishConfig::MutableInstanceSpecific::set_domkey_mapping_config(
    const std::string& domkey_mapping_config_json_path) {
  Json::Value domkey_config_json;
  Json::CharReaderBuilder builder;
  std::ifstream ifs(domkey_mapping_config_json_path);
  std::string error_message;
  if (!Json::parseFromStream(builder, ifs, &domkey_config_json,
                             &error_message)) {
    LOG(ERROR) << "Could not read domkey config file "
               << domkey_mapping_config_json_path << ": " << error_message;
  }
  (*Dictionary())[kDomkeyMappingConfig] = domkey_config_json;
}
const Json::Value& CuttlefishConfig::InstanceSpecific::domkey_mapping_config()
    const {
  return (*Dictionary())[kDomkeyMappingConfig];
}

static constexpr char kEnableGnssGrpcProxy[] = "enable_gnss_grpc_proxy";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_gnss_grpc_proxy(
    const bool enable_gnss_grpc_proxy) {
  (*Dictionary())[kEnableGnssGrpcProxy] = enable_gnss_grpc_proxy;
}
bool CuttlefishConfig::InstanceSpecific::enable_gnss_grpc_proxy() const {
  return (*Dictionary())[kEnableGnssGrpcProxy].asBool();
}

static constexpr char kEnableWebRTC[] = "enable_webrtc";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_webrtc(
    const bool enable_webrtc) {
  (*Dictionary())[kEnableWebRTC] = enable_webrtc;
}
bool CuttlefishConfig::InstanceSpecific::enable_webrtc() const {
  return (*Dictionary())[kEnableWebRTC].asBool();
}

static constexpr char kEnableBootAnimation[] = "enable_bootanimation";
bool CuttlefishConfig::InstanceSpecific::enable_bootanimation() const {
  return (*Dictionary())[kEnableBootAnimation].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_enable_bootanimation(
    bool enable_bootanimation) {
  (*Dictionary())[kEnableBootAnimation] = enable_bootanimation;
}

static constexpr char kEnableUsb[] = "enable_usb";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_usb(bool enable) {
  (*Dictionary())[kEnableUsb] = enable;
}
bool CuttlefishConfig::InstanceSpecific::enable_usb() const {
  return (*Dictionary())[kEnableUsb].asBool();
}

static constexpr char kExtraBootconfigArgsInstanced[] = "extra_bootconfig_args";
std::vector<std::string>
CuttlefishConfig::InstanceSpecific::extra_bootconfig_args() const {
  std::string extra_bootconfig_args_str =
      (*Dictionary())[kExtraBootconfigArgsInstanced].asString();
  std::vector<std::string> bootconfig;
  if (!extra_bootconfig_args_str.empty()) {
    for (absl::string_view arg :
         absl::StrSplit(extra_bootconfig_args_str, ' ')) {
      bootconfig.emplace_back(arg);
    }
  }
  return bootconfig;
}

void CuttlefishConfig::MutableInstanceSpecific::set_extra_bootconfig_args(
    const std::string& extra_bootconfig_args) {
  (*Dictionary())[kExtraBootconfigArgsInstanced] = extra_bootconfig_args;
}

static constexpr char kRecordScreen[] = "record_screen";
void CuttlefishConfig::MutableInstanceSpecific::set_record_screen(
    bool record_screen) {
  (*Dictionary())[kRecordScreen] = record_screen;
}
bool CuttlefishConfig::InstanceSpecific::record_screen() const {
  return (*Dictionary())[kRecordScreen].asBool();
}

static constexpr char kGem5DebugFile[] = "gem5_debug_file";
std::string CuttlefishConfig::InstanceSpecific::gem5_debug_file() const {
  return (*Dictionary())[kGem5DebugFile].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_gem5_debug_file(
    const std::string& gem5_debug_file) {
  (*Dictionary())[kGem5DebugFile] = gem5_debug_file;
}

static constexpr char kMte[] = "mte";
void CuttlefishConfig::MutableInstanceSpecific::set_mte(Mte mte) {
  (*Dictionary())[kMte] = static_cast<int>(mte);
}
Mte CuttlefishConfig::InstanceSpecific::mte() const {
  return static_cast<Mte>((*Dictionary())[kMte].asInt());
}

static constexpr char kEnableKernelLog[] = "enable_kernel_log";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_kernel_log(
    bool enable_kernel_log) {
  (*Dictionary())[kEnableKernelLog] = enable_kernel_log;
}
bool CuttlefishConfig::InstanceSpecific::enable_kernel_log() const {
  return (*Dictionary())[kEnableKernelLog].asBool();
}

static constexpr char kBootSlot[] = "boot_slot";
void CuttlefishConfig::MutableInstanceSpecific::set_boot_slot(
    const std::string& boot_slot) {
  (*Dictionary())[kBootSlot] = boot_slot;
}
std::string CuttlefishConfig::InstanceSpecific::boot_slot() const {
  return (*Dictionary())[kBootSlot].asString();
}

static constexpr char kFailFast[] = "fail_fast";
void CuttlefishConfig::MutableInstanceSpecific::set_fail_fast(bool fail_fast) {
  (*Dictionary())[kFailFast] = fail_fast;
}
bool CuttlefishConfig::InstanceSpecific::fail_fast() const {
  return (*Dictionary())[kFailFast].asBool();
}

static constexpr char kVhostUserBlock[] = "vhost_user_block";
void CuttlefishConfig::MutableInstanceSpecific::set_vhost_user_block(
    bool block) {
  (*Dictionary())[kVhostUserBlock] = block;
}
bool CuttlefishConfig::InstanceSpecific::vhost_user_block() const {
  return (*Dictionary())[kVhostUserBlock].asBool();
}

static constexpr char kVhostUserRtcAvailableClocks[] =
    "vhost_user_rtc_available_clocks";
void CuttlefishConfig::MutableInstanceSpecific::
    set_vhost_user_rtc_available_clocks(
        const std::set<VhostUserRtcClock>& clocks) {
  Json::Value clocks_json(Json::arrayValue);
  for (const VhostUserRtcClock clock : clocks) {
    clocks_json.append(std::string(format_as(clock)));
  }
  (*Dictionary())[kVhostUserRtcAvailableClocks] = clocks_json;
}
Result<std::set<VhostUserRtcClock>>
CuttlefishConfig::InstanceSpecific::vhost_user_rtc_available_clocks() const {
  std::set<VhostUserRtcClock> clocks;
  const Json::Value& clocks_json =
      (*Dictionary())[kVhostUserRtcAvailableClocks];
  if (clocks_json.isNull()) {
    return clocks;
  }
  CF_EXPECT(clocks_json.isArray(),
            "vhost_user_rtc_available_clocks must be a JSON array");
  for (const Json::Value& clock : clocks_json) {
    CF_EXPECT(clock.isString(),
              "vhost_user_rtc_available_clocks entries must be strings");
    clocks.insert(CF_EXPECT(ParseVhostUserRtcClock(clock.asString())));
  }
  return clocks;
}

static constexpr char kVhostUserRtcAlarm[] = "vhost_user_rtc_alarm";
void CuttlefishConfig::MutableInstanceSpecific::set_vhost_user_rtc_alarm(
    bool vhost_user_rtc_alarm) {
  (*Dictionary())[kVhostUserRtcAlarm] = vhost_user_rtc_alarm;
}
bool CuttlefishConfig::InstanceSpecific::vhost_user_rtc_alarm() const {
  return (*Dictionary())[kVhostUserRtcAlarm].asBool();
}

bool CuttlefishConfig::InstanceSpecific::vhost_user_rtc() const {
  const Json::Value& clocks_json =
      (*Dictionary())[kVhostUserRtcAvailableClocks];
  return clocks_json.isArray() && !clocks_json.empty();
}

static constexpr char kTi50[] = "ti50";
void CuttlefishConfig::MutableInstanceSpecific::set_ti50_emulator(
    const std::string& ti50) {
  (*Dictionary())[kTi50] = ti50;
}
std::string CuttlefishConfig::InstanceSpecific::ti50_emulator() const {
  return (*Dictionary())[kTi50].asString();
}

// jcardsim
static constexpr char kEnableJcardSimulator[] = "enable_jcard_simulator";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_jcard_simulator(
    bool enable_jcard_simulator) {
  (*Dictionary())[kEnableJcardSimulator] = enable_jcard_simulator;
}
bool CuttlefishConfig::InstanceSpecific::enable_jcard_simulator() const {
  return (*Dictionary())[kEnableJcardSimulator].asBool();
}

static constexpr char kWebRTCAssetsDir[] = "webrtc_assets_dir";
void CuttlefishConfig::MutableInstanceSpecific::set_webrtc_assets_dir(
    const std::string& webrtc_assets_dir) {
  (*Dictionary())[kWebRTCAssetsDir] = webrtc_assets_dir;
}
std::string CuttlefishConfig::InstanceSpecific::webrtc_assets_dir() const {
  return (*Dictionary())[kWebRTCAssetsDir].asString();
}

static constexpr char kWebrtcTcpPortRange[] = "webrtc_tcp_port_range";
void CuttlefishConfig::MutableInstanceSpecific::set_webrtc_tcp_port_range(
    std::pair<uint16_t, uint16_t> range) {
  Json::Value arr(Json::ValueType::arrayValue);
  arr[0] = range.first;
  arr[1] = range.second;
  (*Dictionary())[kWebrtcTcpPortRange] = arr;
}
std::pair<uint16_t, uint16_t>
CuttlefishConfig::InstanceSpecific::webrtc_tcp_port_range() const {
  std::pair<uint16_t, uint16_t> ret;
  ret.first = (*Dictionary())[kWebrtcTcpPortRange][0].asInt();
  ret.second = (*Dictionary())[kWebrtcTcpPortRange][1].asInt();
  return ret;
}

static constexpr char kWebrtcUdpPortRange[] = "webrtc_udp_port_range";
void CuttlefishConfig::MutableInstanceSpecific::set_webrtc_udp_port_range(
    std::pair<uint16_t, uint16_t> range) {
  Json::Value arr(Json::ValueType::arrayValue);
  arr[0] = range.first;
  arr[1] = range.second;
  (*Dictionary())[kWebrtcUdpPortRange] = arr;
}
std::pair<uint16_t, uint16_t>
CuttlefishConfig::InstanceSpecific::webrtc_udp_port_range() const {
  std::pair<uint16_t, uint16_t> ret;
  ret.first = (*Dictionary())[kWebrtcUdpPortRange][0].asInt();
  ret.second = (*Dictionary())[kWebrtcUdpPortRange][1].asInt();
  return ret;
}

static constexpr char kWebrtcFrameRepeatIntervalMs[] =
    "webrtc_frame_repeat_interval_ms";
void CuttlefishConfig::MutableInstanceSpecific::
    set_webrtc_frame_repeat_interval_ms(int interval_ms) {
  (*Dictionary())[kWebrtcFrameRepeatIntervalMs] = interval_ms;
}
int CuttlefishConfig::InstanceSpecific::webrtc_frame_repeat_interval_ms()
    const {
  // Configs written before this setting existed don't have the key; keep the
  // historical 20ms rather than reading 0, which would busy-loop the repeater.
  if (!Dictionary()->isMember(kWebrtcFrameRepeatIntervalMs)) {
    return 20;
  }
  return (*Dictionary())[kWebrtcFrameRepeatIntervalMs].asInt();
}

static constexpr char kGrpcConfig[] = "grpc_config";
std::string CuttlefishConfig::InstanceSpecific::grpc_socket_path() const {
  return (*Dictionary())[kGrpcConfig].asString();
}

void CuttlefishConfig::MutableInstanceSpecific::set_grpc_socket_path(
    const std::string& socket_path) {
  (*Dictionary())[kGrpcConfig] = socket_path;
}

static constexpr char kSmt[] = "smt";
void CuttlefishConfig::MutableInstanceSpecific::set_smt(bool smt) {
  (*Dictionary())[kSmt] = smt;
}
bool CuttlefishConfig::InstanceSpecific::smt() const {
  return (*Dictionary())[kSmt].asBool();
}

static constexpr char kCrosvmBinary[] = "crosvm_binary";
std::string CuttlefishConfig::InstanceSpecific::crosvm_binary() const {
  return (*Dictionary())[kCrosvmBinary].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_binary(
    const std::string& crosvm_binary) {
  (*Dictionary())[kCrosvmBinary] = crosvm_binary;
}

void CuttlefishConfig::MutableInstanceSpecific::SetPath(
    const std::string& key, const std::string& path) {
  if (!path.empty()) {
    (*Dictionary())[key] = AbsolutePath(path);
  }
}

static constexpr char kSeccompPolicyDir[] = "seccomp_policy_dir";
void CuttlefishConfig::MutableInstanceSpecific::set_seccomp_policy_dir(
    const std::string& seccomp_policy_dir) {
  if (seccomp_policy_dir.empty()) {
    (*Dictionary())[kSeccompPolicyDir] = seccomp_policy_dir;
    return;
  }
  SetPath(kSeccompPolicyDir, seccomp_policy_dir);
}
std::string CuttlefishConfig::InstanceSpecific::seccomp_policy_dir() const {
  return (*Dictionary())[kSeccompPolicyDir].asString();
}

static constexpr char kQemuBinaryDir[] = "qemu_binary_dir";
std::string CuttlefishConfig::InstanceSpecific::qemu_binary_dir() const {
  return (*Dictionary())[kQemuBinaryDir].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_qemu_binary_dir(
    const std::string& qemu_binary_dir) {
  (*Dictionary())[kQemuBinaryDir] = qemu_binary_dir;
}

static constexpr char kVhostNet[] = "vhost_net";
void CuttlefishConfig::MutableInstanceSpecific::set_vhost_net(bool vhost_net) {
  (*Dictionary())[kVhostNet] = vhost_net;
}
bool CuttlefishConfig::InstanceSpecific::vhost_net() const {
  return (*Dictionary())[kVhostNet].asBool();
}

static constexpr char kOpenThreadNodeId[] = "openthread_node_id";
void CuttlefishConfig::MutableInstanceSpecific::set_openthread_node_id(
    int node_id) {
  (*Dictionary())[kOpenThreadNodeId] = node_id;
}
int CuttlefishConfig::InstanceSpecific::openthread_node_id() const {
  return (*Dictionary())[kOpenThreadNodeId].asInt();
}

static constexpr char kVhostUserVsock[] = "vhost_user_vsock";
void CuttlefishConfig::MutableInstanceSpecific::set_vhost_user_vsock(
    bool vhost_user_vsock) {
  (*Dictionary())[kVhostUserVsock] = vhost_user_vsock;
}
bool CuttlefishConfig::InstanceSpecific::vhost_user_vsock() const {
  return (*Dictionary())[kVhostUserVsock].asBool();
}

static constexpr char kMultiportConsoles[] = "multiport_consoles";
static constexpr char kMultiportConsoleBluetooth[] = "bluetooth";
static constexpr char kMultiportConsoleUwb[] = "uwb";
static constexpr char kMultiportConsoleNfc[] = "nfc";
void CuttlefishConfig::MutableInstanceSpecific::set_multiport_consoles(
    const ::cuttlefish::config::MultiportConsoles& multiport_consoles) {
  Json::Value consoles_json(Json::objectValue);
  if (!multiport_consoles.bluetooth().empty()) {
    consoles_json[kMultiportConsoleBluetooth] = multiport_consoles.bluetooth();
  }
  if (!multiport_consoles.uwb().empty()) {
    consoles_json[kMultiportConsoleUwb] = multiport_consoles.uwb();
  }
  if (!multiport_consoles.nfc().empty()) {
    consoles_json[kMultiportConsoleNfc] = multiport_consoles.nfc();
  }
  (*Dictionary())[kMultiportConsoles] = std::move(consoles_json);
}
::cuttlefish::config::MultiportConsoles
CuttlefishConfig::InstanceSpecific::multiport_consoles() const {
  cuttlefish::config::MultiportConsoles multiport_consoles;
  if (!Dictionary()->isMember(kMultiportConsoles)) {
    return multiport_consoles;
  }
  const Json::Value& consoles_json = (*Dictionary())[kMultiportConsoles];
  multiport_consoles.set_bluetooth(
      consoles_json[kMultiportConsoleBluetooth].asString());
  multiport_consoles.set_uwb(consoles_json[kMultiportConsoleUwb].asString());
  multiport_consoles.set_nfc(consoles_json[kMultiportConsoleNfc].asString());
  return multiport_consoles;
}

static constexpr char kRilDns[] = "ril_dns";
void CuttlefishConfig::MutableInstanceSpecific::set_ril_dns(
    const std::string& ril_dns) {
  (*Dictionary())[kRilDns] = ril_dns;
}
std::string CuttlefishConfig::InstanceSpecific::ril_dns() const {
  return (*Dictionary())[kRilDns].asString();
}

static constexpr char kRilIpaddr[] = "ril_ipaddr";
void CuttlefishConfig::MutableInstanceSpecific::set_ril_ipaddr(
    const std::string& ril_ipaddr) {
  (*Dictionary())[kRilIpaddr] = ril_ipaddr;
}
std::string CuttlefishConfig::InstanceSpecific::ril_ipaddr() const {
  return (*Dictionary())[kRilIpaddr].asString();
}

static constexpr char kRilGateway[] = "ril_gateway";
void CuttlefishConfig::MutableInstanceSpecific::set_ril_gateway(
    const std::string& ril_gateway) {
  (*Dictionary())[kRilGateway] = ril_gateway;
}
std::string CuttlefishConfig::InstanceSpecific::ril_gateway() const {
  return (*Dictionary())[kRilGateway].asString();
}

static constexpr char kRilBroadcast[] = "ril_broadcast";
void CuttlefishConfig::MutableInstanceSpecific::set_ril_broadcast(
    const std::string& ril_broadcast) {
  (*Dictionary())[kRilBroadcast] = ril_broadcast;
}
std::string CuttlefishConfig::InstanceSpecific::ril_broadcast() const {
  return (*Dictionary())[kRilBroadcast].asString();
}

static constexpr char kRilPrefixlen[] = "ril_prefixlen";
void CuttlefishConfig::MutableInstanceSpecific::set_ril_prefixlen(
    uint8_t ril_prefixlen) {
  (*Dictionary())[kRilPrefixlen] = static_cast<Json::UInt>(ril_prefixlen);
}
uint8_t CuttlefishConfig::InstanceSpecific::ril_prefixlen() const {
  return static_cast<uint8_t>((*Dictionary())[kRilPrefixlen].asUInt());
}

static constexpr char kDisplayConfigs[] = "display_configs";
static constexpr char kXRes[] = "x_res";
static constexpr char kYRes[] = "y_res";
static constexpr char kDpi[] = "dpi";
static constexpr char kRefreshRateHz[] = "refresh_rate_hz";
static constexpr char kOverlays[] = "overlays";
std::vector<CuttlefishConfig::DisplayConfig>
CuttlefishConfig::InstanceSpecific::display_configs() const {
  std::vector<DisplayConfig> display_configs;
  for (auto& display_config_json : (*Dictionary())[kDisplayConfigs]) {
    DisplayConfig display_config = {};
    display_config.width = display_config_json[kXRes].asInt();
    display_config.height = display_config_json[kYRes].asInt();
    display_config.dpi = display_config_json[kDpi].asInt();
    display_config.refresh_rate_hz =
        display_config_json[kRefreshRateHz].asInt();
    display_config.overlays = display_config_json[kOverlays].asString();
    display_configs.emplace_back(display_config);
  }
  return display_configs;
}
void CuttlefishConfig::MutableInstanceSpecific::set_display_configs(
    const std::vector<DisplayConfig>& display_configs) {
  Json::Value display_configs_json(Json::arrayValue);

  for (const DisplayConfig& display_configs : display_configs) {
    Json::Value display_config_json(Json::objectValue);
    display_config_json[kXRes] = display_configs.width;
    display_config_json[kYRes] = display_configs.height;
    display_config_json[kDpi] = display_configs.dpi;
    display_config_json[kRefreshRateHz] = display_configs.refresh_rate_hz;
    display_config_json[kOverlays] = display_configs.overlays;
    display_configs_json.append(display_config_json);
  }

  (*Dictionary())[kDisplayConfigs] = display_configs_json;
}

static constexpr char kTouchpadConfigs[] = "touchpad_configs";
static constexpr char kTouchpadType[] = "type";

Json::Value CuttlefishConfig::TouchpadConfig::Serialize(
    const CuttlefishConfig::TouchpadConfig& config) {
  Json::Value config_json(Json::objectValue);
  config_json[kXRes] = config.width;
  config_json[kYRes] = config.height;
  config_json[kTouchpadType] = static_cast<int>(config.type);

  return config_json;
}

CuttlefishConfig::TouchpadConfig CuttlefishConfig::TouchpadConfig::Deserialize(
    const Json::Value& config_json) {
  TouchpadConfig touchpad_config = {};
  touchpad_config.width = config_json[kXRes].asInt();
  touchpad_config.height = config_json[kYRes].asInt();
  if (config_json.isMember(kTouchpadType)) {
    touchpad_config.type =
        static_cast<TouchpadConfig::Type>(config_json[kTouchpadType].asInt());
  }

  return touchpad_config;
}

std::vector<CuttlefishConfig::TouchpadConfig>
CuttlefishConfig::InstanceSpecific::touchpad_configs() const {
  std::vector<TouchpadConfig> touchpad_configs;
  for (auto& touchpad_config_json : (*Dictionary())[kTouchpadConfigs]) {
    auto touchpad_config = TouchpadConfig::Deserialize(touchpad_config_json);
    touchpad_configs.emplace_back(touchpad_config);
  }
  return touchpad_configs;
}
void CuttlefishConfig::MutableInstanceSpecific::set_touchpad_configs(
    const std::vector<TouchpadConfig>& touchpad_configs) {
  Json::Value touchpad_configs_json(Json::arrayValue);

  for (const TouchpadConfig& touchpad_config : touchpad_configs) {
    touchpad_configs_json.append(TouchpadConfig::Serialize(touchpad_config));
  }

  (*Dictionary())[kTouchpadConfigs] = touchpad_configs_json;
}

static constexpr char kTargetArch[] = "target_arch";
void CuttlefishConfig::MutableInstanceSpecific::set_target_arch(
    Arch target_arch) {
  (*Dictionary())[kTargetArch] = static_cast<int>(target_arch);
}
Arch CuttlefishConfig::InstanceSpecific::target_arch() const {
  return static_cast<Arch>((*Dictionary())[kTargetArch].asInt());
}

static constexpr char kDeviceType[] = "device_type";
void CuttlefishConfig::MutableInstanceSpecific::set_device_type(
    DeviceType type) {
  (*Dictionary())[kDeviceType] = static_cast<int>(type);
}
DeviceType CuttlefishConfig::InstanceSpecific::device_type() const {
  return static_cast<DeviceType>((*Dictionary())[kDeviceType].asInt());
}

static constexpr char kEnableSandbox[] = "enable_sandbox";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_sandbox(
    const bool enable_sandbox) {
  (*Dictionary())[kEnableSandbox] = enable_sandbox;
}
bool CuttlefishConfig::InstanceSpecific::enable_sandbox() const {
  return (*Dictionary())[kEnableSandbox].asBool();
}
static constexpr char kEnableVirtiofs[] = "enable_virtiofs";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_virtiofs(
    const bool enable_virtiofs) {
  (*Dictionary())[kEnableVirtiofs] = enable_virtiofs;
}
bool CuttlefishConfig::InstanceSpecific::enable_virtiofs() const {
  return (*Dictionary())[kEnableVirtiofs].asBool();
}
static constexpr char kConsole[] = "console";
void CuttlefishConfig::MutableInstanceSpecific::set_console(bool console) {
  (*Dictionary())[kConsole] = console;
}
bool CuttlefishConfig::InstanceSpecific::console() const {
  return (*Dictionary())[kConsole].asBool();
}
std::string CuttlefishConfig::InstanceSpecific::console_dev() const {
  auto can_use_virtio_console = !kgdb() && !use_bootloader();
  std::string console_dev;
  if (can_use_virtio_console || VmManagerIsGem5(*config_)) {
    // If kgdb and the bootloader are disabled, the Android serial console
    // spawns on a virtio-console port. If the bootloader is enabled, virtio
    // console can't be used since uboot doesn't support it.
    console_dev = "hvc1";
  } else {
    // QEMU and Gem5 emulate pl011 on ARM/ARM64, but QEMU and crosvm on other
    // architectures emulate ns16550a/uart8250 instead.
    Arch target = target_arch();
    if ((target == Arch::Arm64 || target == Arch::Arm) &&
        !VmManagerIsCrosvm(*config_)) {
      console_dev = "ttyAMA0";
    } else {
      console_dev = "ttyS0";
    }
  }
  return console_dev;
}

static constexpr char kModemSimulatorPorts[] = "modem_simulator_ports";
std::string CuttlefishConfig::InstanceSpecific::modem_simulator_ports() const {
  return (*Dictionary())[kModemSimulatorPorts].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_modem_simulator_ports(
    const std::string& modem_simulator_ports) {
  (*Dictionary())[kModemSimulatorPorts] = modem_simulator_ports;
}

static constexpr char kEnableModemNetsim[] = "enable_modem_netsim";
bool CuttlefishConfig::InstanceSpecific::enable_modem_netsim() const {
  return (*Dictionary())[kEnableModemNetsim].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_enable_modem_netsim(
    bool enable) {
  (*Dictionary())[kEnableModemNetsim] = enable;
}

std::string CuttlefishConfig::InstanceSpecific::launcher_log_path() const {
  return AbsolutePath(PerInstanceLogPath(kLogNameLauncher));
}

std::string CuttlefishConfig::InstanceSpecific::sdcard_path() const {
  return AbsolutePath(PerInstancePath("sdcard.img"));
}

std::string CuttlefishConfig::InstanceSpecific::sdcard_overlay_path() const {
  return AbsolutePath(PerInstancePath("sdcard_overlay.img"));
}

std::string CuttlefishConfig::InstanceSpecific::persistent_composite_disk_path()
    const {
  return AbsolutePath(PerInstancePath("persistent_composite.img"));
}

std::string
CuttlefishConfig::InstanceSpecific::persistent_ap_composite_disk_path() const {
  return AbsolutePath(PerInstancePath("ap_persistent_composite.img"));
}

std::string
CuttlefishConfig::InstanceSpecific::persistent_ap_composite_overlay_path()
    const {
  return AbsolutePath(PerInstancePath("ap_persistent_composite_overlay.img"));
}

std::string CuttlefishConfig::InstanceSpecific::os_composite_disk_path() const {
  return AbsolutePath(PerInstancePath("os_composite.img"));
}

std::string CuttlefishConfig::InstanceSpecific::ap_composite_disk_path() const {
  return AbsolutePath(PerInstancePath("ap_composite.img"));
}

std::string CuttlefishConfig::InstanceSpecific::ap_uboot_env_image_path()
    const {
  return AbsolutePath(PerInstancePath("ap_uboot_env.img"));
}

std::string CuttlefishConfig::InstanceSpecific::generated_esp_image_path()
    const {
  return AbsolutePath(PerInstancePath("esp.img"));
}

std::string CuttlefishConfig::InstanceSpecific::ap_esp_image_path() const {
  return AbsolutePath(PerInstancePath("ap_esp.img"));
}

static constexpr char kMobileBridgeName[] = "mobile_bridge_name";

std::string CuttlefishConfig::InstanceSpecific::audio_server_path() const {
  return AbsolutePath(PerInstanceInternalUdsPath("audio_server.sock"));
}

BootFlow CuttlefishConfig::InstanceSpecific::boot_flow() const {
  // The android_esp image is either generated from the EFI loader or
  // prebuilt by the Android build.
  const bool android_efi_loader_flow_used =
      !android_efi_loader().empty() || !android_esp_image().empty();

  const bool chromeos_disk_flow_used = !chromeos_disk().empty();

  const bool chromeos_flow_used =
      !chromeos_kernel_path().empty() || !chromeos_root_image().empty();

  const bool linux_flow_used = !linux_kernel_path().empty() ||
                               !linux_initramfs_path().empty() ||
                               !linux_root_image().empty();

  const bool fuchsia_flow_used = !fuchsia_zedboot_path().empty() ||
                                 !fuchsia_root_image().empty() ||
                                 !fuchsia_multiboot_bin_path().empty();

  if (android_efi_loader_flow_used) {
    return BootFlow::AndroidEfiLoader;
  } else if (chromeos_flow_used) {
    return BootFlow::ChromeOs;
  } else if (chromeos_disk_flow_used) {
    return BootFlow::ChromeOsDisk;
  } else if (linux_flow_used) {
    return BootFlow::Linux;
  } else if (fuchsia_flow_used) {
    return BootFlow::Fuchsia;
  } else {
    return BootFlow::Android;
  }
}

std::string CuttlefishConfig::InstanceSpecific::mobile_bridge_name() const {
  return (*Dictionary())[kMobileBridgeName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_mobile_bridge_name(
    const std::string& mobile_bridge_name) {
  (*Dictionary())[kMobileBridgeName] = mobile_bridge_name;
}

static constexpr char kMobileTapName[] = "mobile_tap_name";
std::string CuttlefishConfig::InstanceSpecific::mobile_tap_name() const {
  return (*Dictionary())[kMobileTapName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_mobile_tap_name(
    const std::string& mobile_tap_name) {
  (*Dictionary())[kMobileTapName] = mobile_tap_name;
}

static constexpr char kMobileMac[] = "mobile_mac";
std::string CuttlefishConfig::InstanceSpecific::mobile_mac() const {
  return (*Dictionary())[kMobileMac].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_mobile_mac(
    const std::string& mac) {
  (*Dictionary())[kMobileMac] = mac;
}

static constexpr char kWifiTapName[] = "wifi_tap_name";
std::string CuttlefishConfig::InstanceSpecific::wifi_tap_name() const {
  return (*Dictionary())[kWifiTapName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_wifi_tap_name(
    const std::string& wifi_tap_name) {
  (*Dictionary())[kWifiTapName] = wifi_tap_name;
}

static constexpr char kHasWifi[] = "has_wifi_card";
bool CuttlefishConfig::InstanceSpecific::has_wifi_card() const {
  return (*Dictionary())[kHasWifi].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_has_wifi_card(
    bool has_wifi_card) {
  (*Dictionary())[kHasWifi] = has_wifi_card;
}

static constexpr char kWifiBridgeName[] = "wifi_bridge_name";
std::string CuttlefishConfig::InstanceSpecific::wifi_bridge_name() const {
  return (*Dictionary())[kWifiBridgeName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_wifi_bridge_name(
    const std::string& wifi_bridge_name) {
  (*Dictionary())[kWifiBridgeName] = wifi_bridge_name;
}

static constexpr char kWifiMac[] = "wifi_mac";
std::string CuttlefishConfig::InstanceSpecific::wifi_mac() const {
  return (*Dictionary())[kWifiMac].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_wifi_mac(
    const std::string& mac) {
  (*Dictionary())[kWifiMac] = mac;
}

static constexpr char kAdbMac[] = "adb_mac";
std::string CuttlefishConfig::InstanceSpecific::adb_mac() const {
  return (*Dictionary())[kAdbMac].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_adb_mac(
    const std::string& mac) {
  (*Dictionary())[kAdbMac] = mac;
}

static constexpr char kUseBridgedWifiTap[] = "use_bridged_wifi_tap";
bool CuttlefishConfig::InstanceSpecific::use_bridged_wifi_tap() const {
  return (*Dictionary())[kUseBridgedWifiTap].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_use_bridged_wifi_tap(
    bool use_bridged_wifi_tap) {
  (*Dictionary())[kUseBridgedWifiTap] = use_bridged_wifi_tap;
}

static constexpr char kEthernetTapName[] = "ethernet_tap_name";
std::string CuttlefishConfig::InstanceSpecific::ethernet_tap_name() const {
  return (*Dictionary())[kEthernetTapName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_ethernet_tap_name(
    const std::string& ethernet_tap_name) {
  (*Dictionary())[kEthernetTapName] = ethernet_tap_name;
}

static constexpr char kEthernetBridgeName[] = "ethernet_bridge_name";
std::string CuttlefishConfig::InstanceSpecific::ethernet_bridge_name() const {
  return (*Dictionary())[kEthernetBridgeName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_ethernet_bridge_name(
    const std::string& ethernet_bridge_name) {
  (*Dictionary())[kEthernetBridgeName] = ethernet_bridge_name;
}

static constexpr char kEthernetMac[] = "ethernet_mac";
std::string CuttlefishConfig::InstanceSpecific::ethernet_mac() const {
  return (*Dictionary())[kEthernetMac].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_ethernet_mac(
    const std::string& mac) {
  (*Dictionary())[kEthernetMac] = mac;
}

static constexpr char kEthernetIPV6[] = "ethernet_ipv6";
std::string CuttlefishConfig::InstanceSpecific::ethernet_ipv6() const {
  return (*Dictionary())[kEthernetIPV6].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_ethernet_ipv6(
    const std::string& ip) {
  (*Dictionary())[kEthernetIPV6] = ip;
}

static constexpr char kHasBluetooth[] = "has_bluetooth";
bool CuttlefishConfig::InstanceSpecific::has_bluetooth() const {
  return (*Dictionary())[kHasBluetooth].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_has_bluetooth(
    bool has_bluetooth) {
  (*Dictionary())[kHasBluetooth] = has_bluetooth;
}

static constexpr char kRequiresHostBluetoothConnector[] =
    "enable_host_bluetooth_connector";
bool CuttlefishConfig::InstanceSpecific::enable_host_bluetooth_connector()
    const {
  return (*Dictionary())[kRequiresHostBluetoothConnector].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::
    set_enable_host_bluetooth_connector(bool enable_host_bluetooth) {
  (*Dictionary())[kRequiresHostBluetoothConnector] = enable_host_bluetooth;
}

static constexpr char kEnableHostUwbConnector[] = "enable_host_uwb_connector";
bool CuttlefishConfig::InstanceSpecific::enable_host_uwb_connector() const {
  return (*Dictionary())[kEnableHostUwbConnector].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_enable_host_uwb_connector(
    bool enable_host_uwb) {
  (*Dictionary())[kEnableHostUwbConnector] = enable_host_uwb;
}

static constexpr char kUseCvdalloc[] = "use_cvdalloc";
bool CuttlefishConfig::InstanceSpecific::use_cvdalloc() const {
  return (*Dictionary())[kUseCvdalloc].asBool();
}
void CuttlefishConfig::MutableInstanceSpecific::set_use_cvdalloc(
    bool use_cvdalloc) {
  (*Dictionary())[kUseCvdalloc] = use_cvdalloc;
}

static constexpr char kSessionId[] = "session_id";
uint32_t CuttlefishConfig::InstanceSpecific::session_id() const {
  return (*Dictionary())[kSessionId].asUInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_session_id(
    uint32_t session_id) {
  (*Dictionary())[kSessionId] = session_id;
}

static constexpr char kVsockGuestCid[] = "vsock_guest_cid";
int CuttlefishConfig::InstanceSpecific::vsock_guest_cid() const {
  return (*Dictionary())[kVsockGuestCid].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vsock_guest_cid(
    int vsock_guest_cid) {
  (*Dictionary())[kVsockGuestCid] = vsock_guest_cid;
}

static constexpr char kVsockGuestGroup[] = "vsock_guest_group";
std::string CuttlefishConfig::InstanceSpecific::vsock_guest_group() const {
  return (*Dictionary())[kVsockGuestGroup].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_vsock_guest_group(
    const std::string& vsock_guest_group) {
  (*Dictionary())[kVsockGuestGroup] = vsock_guest_group;
}

static constexpr char kUuid[] = "uuid";
std::string CuttlefishConfig::InstanceSpecific::uuid() const {
  return (*Dictionary())[kUuid].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_uuid(
    const std::string& uuid) {
  (*Dictionary())[kUuid] = uuid;
}

static constexpr char kEnvironmentName[] = "environment_name";
std::string CuttlefishConfig::InstanceSpecific::environment_name() const {
  return (*Dictionary())[kEnvironmentName].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_environment_name(
    const std::string& env_name) {
  (*Dictionary())[kEnvironmentName] = env_name;
}

std::string CuttlefishConfig::InstanceSpecific::CrosvmSocketPath() const {
  return PerInstanceInternalUdsPath("crosvm_control.sock");
}

std::string CuttlefishConfig::InstanceSpecific::OpenwrtCrosvmSocketPath()
    const {
  return PerInstanceInternalUdsPath("ap_control.sock");
}

std::string CuttlefishConfig::InstanceSpecific::DisplayServerSocketPath()
    const {
  return PerInstanceInternalUdsPath("display_server.sock");
}

static constexpr char kHostPort[] = "adb_host_port";
int CuttlefishConfig::InstanceSpecific::adb_host_port() const {
  return (*Dictionary())[kHostPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_adb_host_port(int port) {
  (*Dictionary())[kHostPort] = port;
}

static constexpr char kFastbootHostPort[] = "fastboot_host_port";
int CuttlefishConfig::InstanceSpecific::fastboot_host_port() const {
  return (*Dictionary())[kFastbootHostPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_fastboot_host_port(
    int port) {
  (*Dictionary())[kFastbootHostPort] = port;
}

static constexpr char kModemSimulatorId[] = "modem_simulator_host_id";
int CuttlefishConfig::InstanceSpecific::modem_simulator_host_id() const {
  return (*Dictionary())[kModemSimulatorId].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_modem_simulator_host_id(
    int id) {
  (*Dictionary())[kModemSimulatorId] = id;
}

static constexpr char kAdbIPAndPort[] = "adb_ip_and_port";
std::string CuttlefishConfig::InstanceSpecific::adb_ip_and_port() const {
  return (*Dictionary())[kAdbIPAndPort].asString();
}
void CuttlefishConfig::MutableInstanceSpecific::set_adb_ip_and_port(
    const std::string& ip_port) {
  (*Dictionary())[kAdbIPAndPort] = ip_port;
}

std::string CuttlefishConfig::InstanceSpecific::adb_device_name() const {
  if (!adb_ip_and_port().empty()) {
    return adb_ip_and_port();
  }
  LOG(ERROR) << "no adb_mode found, returning bad device name";
  return "NO_ADB_MODE_SET_NO_VALID_DEVICE_NAME";
}

static constexpr char kQemuVncServerPort[] = "qemu_vnc_server_port";
int CuttlefishConfig::InstanceSpecific::qemu_vnc_server_port() const {
  return (*Dictionary())[kQemuVncServerPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_qemu_vnc_server_port(
    int qemu_vnc_server_port) {
  (*Dictionary())[kQemuVncServerPort] = qemu_vnc_server_port;
}

static constexpr char kTombstoneReceiverPort[] = "tombstone_receiver_port";
int CuttlefishConfig::InstanceSpecific::tombstone_receiver_port() const {
  return (*Dictionary())[kTombstoneReceiverPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_tombstone_receiver_port(
    int tombstone_receiver_port) {
  (*Dictionary())[kTombstoneReceiverPort] = tombstone_receiver_port;
}

static constexpr char kAudioControlServerPort[] = "audiocontrol_server_port";
int CuttlefishConfig::InstanceSpecific::audiocontrol_server_port() const {
  return (*Dictionary())[kAudioControlServerPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_audiocontrol_server_port(
    int audiocontrol_server_port) {
  (*Dictionary())[kAudioControlServerPort] = audiocontrol_server_port;
}

static constexpr char kLightsServerPort[] = "lights_server_port";
int CuttlefishConfig::InstanceSpecific::lights_server_port() const {
  return (*Dictionary())[kLightsServerPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_lights_server_port(
    int lights_server_port) {
  (*Dictionary())[kLightsServerPort] = lights_server_port;
}

static constexpr char kCameraServerPort[] = "camera_server_port";
int CuttlefishConfig::InstanceSpecific::camera_server_port() const {
  return (*Dictionary())[kCameraServerPort].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_camera_server_port(
    int camera_server_port) {
  (*Dictionary())[kCameraServerPort] = camera_server_port;
}

static constexpr char kWebrtcDeviceId[] = "webrtc_device_id";
void CuttlefishConfig::MutableInstanceSpecific::set_webrtc_device_id(
    const std::string& id) {
  (*Dictionary())[kWebrtcDeviceId] = id;
}
std::string CuttlefishConfig::InstanceSpecific::webrtc_device_id() const {
  return (*Dictionary())[kWebrtcDeviceId].asString();
}

static constexpr char kStartRootcanal[] = "start_rootcanal";
void CuttlefishConfig::MutableInstanceSpecific::set_start_rootcanal(
    bool start) {
  (*Dictionary())[kStartRootcanal] = start;
}
bool CuttlefishConfig::InstanceSpecific::start_rootcanal() const {
  return (*Dictionary())[kStartRootcanal].asBool();
}

static constexpr char kStartCasimir[] = "start_casimir";
void CuttlefishConfig::MutableInstanceSpecific::set_start_casimir(bool start) {
  (*Dictionary())[kStartCasimir] = start;
}
bool CuttlefishConfig::InstanceSpecific::start_casimir() const {
  return (*Dictionary())[kStartCasimir].asBool();
}

static constexpr char kStartPica[] = "start_pica";
void CuttlefishConfig::MutableInstanceSpecific::set_start_pica(bool start) {
  (*Dictionary())[kStartPica] = start;
}
bool CuttlefishConfig::InstanceSpecific::start_pica() const {
  return (*Dictionary())[kStartPica].asBool();
}

static constexpr char kStartNetsim[] = "start_netsim";
void CuttlefishConfig::MutableInstanceSpecific::set_start_netsim(bool start) {
  (*Dictionary())[kStartNetsim] = start;
}
bool CuttlefishConfig::InstanceSpecific::start_netsim() const {
  return (*Dictionary())[kStartNetsim].asBool();
}

// TODO(b/288987294) Remove this when separating environment is done
static constexpr char kStartWmediumdInstance[] = "start_wmediumd_instance";
void CuttlefishConfig::MutableInstanceSpecific::set_start_wmediumd_instance(
    bool start) {
  (*Dictionary())[kStartWmediumdInstance] = start;
}
bool CuttlefishConfig::InstanceSpecific::start_wmediumd_instance() const {
  return (*Dictionary())[kStartWmediumdInstance].asBool();
}

static constexpr char kMcu[] = "mcu";
void CuttlefishConfig::MutableInstanceSpecific::set_mcu(
    const Json::Value& cfg) {
  (*Dictionary())[kMcu] = cfg;
}
const Json::Value& CuttlefishConfig::InstanceSpecific::mcu() const {
  return (*Dictionary())[kMcu];
}

static constexpr char kApBootFlow[] = "ap_boot_flow";
void CuttlefishConfig::MutableInstanceSpecific::set_ap_boot_flow(
    APBootFlow flow) {
  (*Dictionary())[kApBootFlow] = static_cast<int>(flow);
}
APBootFlow CuttlefishConfig::InstanceSpecific::ap_boot_flow() const {
  return static_cast<APBootFlow>((*Dictionary())[kApBootFlow].asInt());
}

static constexpr char kCrosvmUseBalloon[] = "crosvm_use_balloon";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_use_balloon(
    const bool use_balloon) {
  (*Dictionary())[kCrosvmUseBalloon] = use_balloon;
}
bool CuttlefishConfig::InstanceSpecific::crosvm_use_balloon() const {
  return (*Dictionary())[kCrosvmUseBalloon].asBool();
}

static constexpr char kCrosvmUseRng[] = "crosvm_use_rng";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_use_rng(
    const bool use_rng) {
  (*Dictionary())[kCrosvmUseRng] = use_rng;
}
bool CuttlefishConfig::InstanceSpecific::crosvm_use_rng() const {
  return (*Dictionary())[kCrosvmUseRng].asBool();
}

static constexpr char kCrosvmUsePmem[] = "use_pmem";
void CuttlefishConfig::MutableInstanceSpecific::set_use_pmem(
    const bool use_pmem) {
  (*Dictionary())[kCrosvmUsePmem] = use_pmem;
}
bool CuttlefishConfig::InstanceSpecific::use_pmem() const {
  return (*Dictionary())[kCrosvmUsePmem].asBool();
}

static constexpr char kCrosvmHugepages[] = "crosvm_hugepages";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_hugepages(
    const bool hugepages) {
  (*Dictionary())[kCrosvmHugepages] = hugepages;
}
bool CuttlefishConfig::InstanceSpecific::crosvm_hugepages() const {
  return (*Dictionary())[kCrosvmHugepages].asBool();
}

static constexpr char kEnablePkvm[] = "enable_pkvm";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_pkvm(
    bool enable_pkvm) {
  (*Dictionary())[kEnablePkvm] = enable_pkvm;
}
bool CuttlefishConfig::InstanceSpecific::enable_pkvm() const {
  return (*Dictionary())[kEnablePkvm].asBool();
}

static constexpr char kCrosvmAcpiTable[] = "crosvm_acpi_table";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_acpi_table(
    const std::string& acpi_table) {
  (*Dictionary())[kCrosvmAcpiTable] = acpi_table;
}
std::string CuttlefishConfig::InstanceSpecific::crosvm_acpi_table() const {
  return (*Dictionary())[kCrosvmAcpiTable].asString();
}

static constexpr char kCrosvmDeviceTreeOverlay[] = "crosvm_device_tree_overlay";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_device_tree_overlay(
    const std::string& device_tree_overlay) {
  (*Dictionary())[kCrosvmDeviceTreeOverlay] = device_tree_overlay;
}
std::string CuttlefishConfig::InstanceSpecific::crosvm_device_tree_overlay()
    const {
  return (*Dictionary())[kCrosvmDeviceTreeOverlay].asString();
}

static constexpr char kCrosvmFileBackedMapping[] = "crosvm_file_backed_mapping";
void CuttlefishConfig::MutableInstanceSpecific::set_crosvm_file_backed_mapping(
    const std::string& file_backed_mapping) {
  (*Dictionary())[kCrosvmFileBackedMapping] = file_backed_mapping;
}
std::string CuttlefishConfig::InstanceSpecific::crosvm_file_backed_mapping()
    const {
  return (*Dictionary())[kCrosvmFileBackedMapping].asString();
}

static constexpr char kEnableTapDevices[] = "enable_tap_devices";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_tap_devices(
    const bool enable_tap_devices) {
  (*Dictionary())[kEnableTapDevices] = enable_tap_devices;
}
bool CuttlefishConfig::InstanceSpecific::enable_tap_devices() const {
  return (*Dictionary())[kEnableTapDevices].asBool();
}

std::string CuttlefishConfig::InstanceSpecific::touch_socket_path(
    int touch_dev_idx) const {
  std::string name = absl::StrCat("touch_", touch_dev_idx, ".sock");
  return PerInstanceInternalUdsPath(name);
}

std::string CuttlefishConfig::InstanceSpecific::touch_events_server_path(
    int touch_dev_idx) const {
  std::string name = absl::StrCat("touch_", touch_dev_idx, ".events.in");
  return PerInstanceInternalUdsPath(name);
}

std::string CuttlefishConfig::InstanceSpecific::touch_capture_server_path(
    int touch_dev_idx) const {
  std::string name = absl::StrCat("touch_", touch_dev_idx, ".events.out");
  return PerInstanceInternalUdsPath(name);
}

std::string CuttlefishConfig::InstanceSpecific::media_socket_path(
    int index) const {
  return PerInstanceInternalUdsPath(absl::StrCat("media_", index, ".sock"));
}

static constexpr char kFrameSockPath[] = "frame_sock_path";
void CuttlefishConfig::MutableInstanceSpecific::set_frames_socket_path(
    const std::string& frame_socket_path) {
  (*Dictionary())[kFrameSockPath] = frame_socket_path;
}

std::string CuttlefishConfig::InstanceSpecific::frames_socket_path() const {
  return (*Dictionary())[kFrameSockPath].asString();
}

static constexpr char kWifiMacPrefix[] = "wifi_mac_prefix";
int CuttlefishConfig::InstanceSpecific::wifi_mac_prefix() const {
  return (*Dictionary())[kWifiMacPrefix].asInt();
}
void CuttlefishConfig::MutableInstanceSpecific::set_wifi_mac_prefix(
    int wifi_mac_prefix) {
  (*Dictionary())[kWifiMacPrefix] = wifi_mac_prefix;
}

static constexpr char kEnableVhalProxyServer[] = "enable_vhal_proxy_server";
void CuttlefishConfig::MutableInstanceSpecific::set_enable_vhal_proxy_server(
    bool enable_vhal_proxy_server) {
  (*Dictionary())[kEnableVhalProxyServer] = enable_vhal_proxy_server;
}
bool CuttlefishConfig::InstanceSpecific::enable_vhal_proxy_server() const {
  return (*Dictionary())[kEnableVhalProxyServer].asBool();
}

static constexpr char kVhalProxyServerPort[] = "vhal_proxy_server_port";
void CuttlefishConfig::MutableInstanceSpecific::set_vhal_proxy_server_port(
    int port) {
  (*Dictionary())[kVhalProxyServerPort] = port;
}
int CuttlefishConfig::InstanceSpecific::vhal_proxy_server_port() const {
  return (*Dictionary())[kVhalProxyServerPort].asInt();
}

static constexpr char kEnableCarAudioControlProxy[] =
    "enable_car_audiocontrol_proxy";
void CuttlefishConfig::MutableInstanceSpecific::
    set_enable_car_audiocontrol_proxy(bool enable_car_audiocontrol_proxy) {
  (*Dictionary())[kEnableCarAudioControlProxy] = enable_car_audiocontrol_proxy;
}
bool CuttlefishConfig::InstanceSpecific::enable_car_audiocontrol_proxy() const {
  return (*Dictionary())[kEnableCarAudioControlProxy].asBool();
}

static constexpr char kVirtualTunerServerPort[] = "virtual_tuner_server_port";
void CuttlefishConfig::MutableInstanceSpecific::set_virtual_tuner_server_port(
    int port) {
  (*Dictionary())[kVirtualTunerServerPort] = port;
}
int CuttlefishConfig::InstanceSpecific::virtual_tuner_server_port() const {
  return (*Dictionary())[kVirtualTunerServerPort].asInt();
}

static constexpr char kAudioOutputStreamsCount[] = "audio_output_streams_count";
void CuttlefishConfig::MutableInstanceSpecific::set_audio_output_streams_count(
    int count) {
  (*Dictionary())[kAudioOutputStreamsCount] = count;
}
int CuttlefishConfig::InstanceSpecific::audio_output_streams_count() const {
  return (*Dictionary())[kAudioOutputStreamsCount].asInt();
}

static constexpr char kAudioSettingsTextProto[] = "audio_settings_textproto";
void CuttlefishConfig::MutableInstanceSpecific::set_audio_settings(
    const ::cuttlefish::config::Audio& audio_settings) {
  std::string textproto;
  CHECK(
      google::protobuf::TextFormat::PrintToString(audio_settings, &textproto));
  (*Dictionary())[kAudioSettingsTextProto] = std::move(textproto);
}
std::optional<::cuttlefish::config::Audio>
CuttlefishConfig::InstanceSpecific::audio_settings() const {
  if (!Dictionary()->isMember(kAudioSettingsTextProto)) {
    return std::nullopt;
  }
  cuttlefish::config::Audio audio_settings;
  CHECK(google::protobuf::TextFormat::ParseFromString(
      (*Dictionary())[kAudioSettingsTextProto].asString(), &audio_settings));
  return audio_settings;
}

static constexpr char kMediaConfigs[] = "media_configs";
static constexpr char kMediaType[] = "type";
static constexpr char kMediaLensFacing[] = "lens_facing";
static constexpr char kMediaDevicePath[] = "device_path";
static constexpr char kMediaInputPath[] = "input_path";
static constexpr char kMediaInputWidth[] = "input_width";
static constexpr char kMediaInputHeight[] = "input_height";
static constexpr char kMediaInputFps[] = "input_fps";

std::vector<CuttlefishConfig::MediaConfig>
CuttlefishConfig::InstanceSpecific::media_configs() const {
  std::vector<MediaConfig> configs;
  for (auto& json : (*Dictionary())[kMediaConfigs]) {
    MediaConfig config = {};
    config.type =
        static_cast<CuttlefishConfig::MediaType>(json[kMediaType].asInt());
    if (json.isMember(kMediaLensFacing)) {
      config.lens_facing = json[kMediaLensFacing].asString();
    }
    if (config.type == CuttlefishConfig::MediaType::kV4l2Proxy) {
      CuttlefishConfig::MediaConfig::V4l2ProxyConfig proxy_config = {};
      if (json.isMember(kMediaDevicePath)) {
        proxy_config.device_path = json[kMediaDevicePath].asString();
      }
      config.v4l2_proxy = proxy_config;
    }
    if (config.type == CuttlefishConfig::MediaType::kV4l2StreamProxy) {
      CuttlefishConfig::MediaConfig::V4l2StreamProxyConfig stream_config = {};
      if (json.isMember(kMediaInputPath)) {
        stream_config.input_path = json[kMediaInputPath].asString();
      }
      if (json.isMember(kMediaInputWidth)) {
        stream_config.input_width = json[kMediaInputWidth].asInt();
      }
      if (json.isMember(kMediaInputHeight)) {
        stream_config.input_height = json[kMediaInputHeight].asInt();
      }
      if (json.isMember(kMediaInputFps)) {
        stream_config.input_fps = json[kMediaInputFps].asString();
      }
      config.v4l2_stream_proxy = stream_config;
    }
    configs.emplace_back(config);
  }
  return configs;
}

void CuttlefishConfig::MutableInstanceSpecific::set_media_configs(
    const std::vector<MediaConfig>& configs) {
  Json::Value configs_json(Json::arrayValue);

  for (const MediaConfig& config : configs) {
    Json::Value json(Json::objectValue);
    json[kMediaType] = static_cast<int>(config.type);
    json[kMediaLensFacing] = config.lens_facing;
    if (config.type == CuttlefishConfig::MediaType::kV4l2Proxy &&
        config.v4l2_proxy.has_value()) {
      json[kMediaDevicePath] = config.v4l2_proxy->device_path;
    }
    if (config.type == CuttlefishConfig::MediaType::kV4l2StreamProxy &&
        config.v4l2_stream_proxy.has_value()) {
      json[kMediaInputPath] = config.v4l2_stream_proxy->input_path;
      json[kMediaInputWidth] = config.v4l2_stream_proxy->input_width;
      json[kMediaInputHeight] = config.v4l2_stream_proxy->input_height;
      json[kMediaInputFps] = config.v4l2_stream_proxy->input_fps;
    }
    configs_json.append(json);
  }

  (*Dictionary())[kMediaConfigs] = configs_json;
}

std::string CuttlefishConfig::InstanceSpecific::PerInstancePath(
    absl::string_view file_name) const {
  return absl::StrCat(instance_dir(), "/", file_name);
}

std::string CuttlefishConfig::InstanceSpecific::PerInstanceInternalPath(
    absl::string_view file_name) const {
  if (file_name.empty()) {
    // Don't append a / if file_name is empty.
    return PerInstancePath(kInternalDirName);
  }
  std::string relative_path = absl::StrCat(kInternalDirName, "/", file_name);
  return PerInstancePath(relative_path);
}

std::string CuttlefishConfig::InstanceSpecific::PerInstanceUdsPath(
    absl::string_view file_name) const {
  return absl::StrCat(instance_uds_dir(), "/", file_name);
}

std::string CuttlefishConfig::InstanceSpecific::PerInstanceInternalUdsPath(
    absl::string_view file_name) const {
  if (file_name.empty()) {
    // Don't append a / if file_name is empty.
    return PerInstanceUdsPath(kInternalDirName);
  }
  std::string relative_path = absl::StrCat(kInternalDirName, "/", file_name);
  return PerInstanceUdsPath(relative_path);
}

std::string CuttlefishConfig::InstanceSpecific::PerInstanceGrpcSocketPath(
    absl::string_view socket_name) const {
  if (socket_name.empty()) {
    // Don't append a / if file_name is empty.
    return PerInstanceUdsPath(kGrpcSocketDirName);
  }
  std::string rel_path = absl::StrCat(kGrpcSocketDirName, "/", socket_name);
  return PerInstanceUdsPath(rel_path);
}

std::string CuttlefishConfig::InstanceSpecific::PerInstanceLogPath(
    absl::string_view file_name) const {
  if (file_name.empty()) {
    // Don't append a / if file_name is empty.
    return PerInstancePath(kLogDirName);
  }
  std::string relative_path = absl::StrCat(kLogDirName, "/", file_name);
  return PerInstancePath(relative_path);
}

std::string CuttlefishConfig::InstanceSpecific::instance_name() const {
  return IdToName(id_);
}

std::string CuttlefishConfig::InstanceSpecific::id() const { return id_; }

}  // namespace cuttlefish
