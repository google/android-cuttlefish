#!/usr/bin/env bash

# Copyright (C) 2025 The Android Open Source Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

set -o errexit -o nounset -o pipefail

arch=$(uname -m)
[ "${arch}" = "x86_64" ] && arch=amd64
[ "${arch}" = "aarch64" ] && arch=arm64

sudo apt-get update
sudo apt-get upgrade -y

# Avoids blocking "Default mirror not found" popup prompt when pbuilder is installed.
echo "pbuilder        pbuilder/mirrorsite     string  https://deb.debian.org/debian" | sudo debconf-set-selections

query_kmodver() {
  local nl='
'
  sudo chroot /mnt/image /usr/bin/dpkg-query -W -f='${db:Status-Status} ${Package}'"${nl}" 'linux-image-[0-9]*' 2>/dev/null |
    awk '$1 == "installed" && $2 !~ /-dbg(sym)?$/ { sub(/^linux-image-/, "", $2); sub(/-unsigned$/, "", $2); print $2 }' |
    LC_ALL=C sort -V |
    tail -n1
}

kmodver_begin=$(query_kmodver)
echo "IMAGE STARTS WITH KERNEL: ${kmodver_begin}"

# Make sure we don't update the kernel image or headers during this process
sudo chroot /mnt/image /usr/bin/apt-mark hold linux-image-cloud-${arch} linux-headers-cloud-${arch}

sudo chroot /mnt/image /usr/bin/apt update
sudo chroot /mnt/image /usr/bin/apt upgrade -y

# Disable systemd mounting tmpfs at /tmp due backwards compatibility issues.
# TODO(b/458388172): Remove line if cvd no longer stores artifacts
# in /tmp by default.
sudo chroot /mnt/image /usr/bin/systemctl mask tmp.mount

# Avoid automatic updates during tests.
# https://manpages.debian.org/trixie/unattended-upgrades/unattended-upgrade.8.en.html
sudo chroot /mnt/image /usr/bin/apt purge -y unattended-upgrades

# Install JDK.
#
# JDK it's not required to launch a CF device. It's required to run
# some of Tradefed tests that are run from the CF host side like
# some CF gfx tests, adb tests, etc.
if [[ "${arch}" == "amd64" ]]; then
  JDK_ARCH=x64
  # https://download.java.net/java/GA/jdk21.0.2/f2283984656d49d69e91c558476027ac/13/GPL/openjdk-21.0.2_linux-x64_bin.tar.gz.sha256
  export JDK21_SHA256SUM=a2def047a73941e01a73739f92755f86b895811afb1f91243db214cff5bdac3f
elif [[ "${arch}" == "arm64" ]]; then
  JDK_ARCH=aarch64
  # https://download.java.net/java/GA/jdk21.0.2/f2283984656d49d69e91c558476027ac/13/GPL/openjdk-21.0.2_linux-aarch64_bin.tar.gz.sha256
  export JDK21_SHA256SUM=08db1392a48d4eb5ea5315cf8f18b89dbaf36cda663ba882cf03c704c9257ec2
else
  echo "** ERROR: UNEXEPCTED ARCH **"; exit 1;
fi
sudo chroot /mnt/image /usr/bin/wget -P /usr/java "https://download.java.net/java/GA/jdk21.0.2/f2283984656d49d69e91c558476027ac/13/GPL/openjdk-21.0.2_linux-${JDK_ARCH}_bin.tar.gz"
if ! echo "$JDK21_SHA256SUM /usr/java/openjdk-21.0.2_linux-${JDK_ARCH}_bin.tar.gz" | sudo chroot /mnt/image /usr/bin/sha256sum -c ; then
  echo "** ERROR: KEY MISMATCH **"; popd >/dev/null; exit 1;
fi
sudo chroot /mnt/image /usr/bin/tar xvzf "/usr/java/openjdk-21.0.2_linux-${JDK_ARCH}_bin.tar.gz" -C /usr/java
sudo chroot /mnt/image /usr/bin/rm "/usr/java/openjdk-21.0.2_linux-${JDK_ARCH}_bin.tar.gz"
ENV_JAVA_HOME='/usr/java/jdk-21.0.2'
echo "JAVA_HOME=$ENV_JAVA_HOME" | sudo chroot /mnt/image /usr/bin/tee -a /etc/environment >/dev/null
echo "JAVA_HOME=$ENV_JAVA_HOME" | sudo chroot /mnt/image /usr/bin/tee -a /etc/profile >/dev/null
echo 'PATH=$JAVA_HOME/bin:$PATH' | sudo chroot /mnt/image /usr/bin/tee -a /etc/profile >/dev/null
echo "PATH=$ENV_JAVA_HOME/bin:/usr/local/bin:/usr/bin:/bin:/usr/local/games:/usr/games" | sudo chroot /mnt/image /usr/bin/tee -a /etc/environment >/dev/null

# install tools dependencies
sudo chroot /mnt/image /usr/bin/apt install -y unzip bzip2 lzop
sudo chroot /mnt/image /usr/bin/apt install -y aapt
sudo chroot /mnt/image /usr/bin/apt install -y adb # needed by tradefed
sudo chroot /mnt/image /usr/bin/apt install -y screen # needed by tradefed

sudo chroot /mnt/image /usr/bin/find /home -ls

# update QEMU version to most recent backport
sudo chroot /mnt/image /usr/bin/apt install -y --only-upgrade qemu-system-x86
sudo chroot /mnt/image /usr/bin/apt install -y --only-upgrade qemu-system-arm
sudo chroot /mnt/image /usr/bin/apt install -y --only-upgrade qemu-system-misc

# Problem: qemu-system-{x86,arm,misc} Recommends pull in Debian edk2 firmware
# packages (ovmf, qemu-efi-*), which Cuttlefish never uses and which remain
# unpatched for CVE-2026-111497 in trixie (b/584040953).
edk2_pkgs=$(sudo chroot /mnt/image /usr/bin/dpkg -l 'ovmf*' 'qemu-efi-*' 2>/dev/null | awk '/^ii/ {print $2}' || true)
if [[ -n "${edk2_pkgs}" ]]; then
  echo "Purging unused EDK2 packages: ${edk2_pkgs}"
  sudo chroot /mnt/image /usr/bin/apt-get purge -y ${edk2_pkgs}
fi

# Install GPU driver dependencies
sudo cp install_nvidia.sh /mnt/image/
sudo chroot /mnt/image /usr/bin/bash install_nvidia.sh
sudo rm /mnt/image/install_nvidia.sh

# GPU support for containers.
sudo chroot /mnt/image /usr/bin/apt install -y gpg
sudo chroot /mnt/image /usr/bin/wget -qO- https://nvidia.github.io/libnvidia-container/gpgkey \
  | sudo chroot /mnt/image /usr/bin/gpg --dearmor -o /usr/share/keyrings/nvidia-container-toolkit-keyring.gpg
sudo tee /mnt/image/etc/apt/sources.list.d/nvidia-container-toolkit.list >/dev/null <<'EOF'
deb [signed-by=/usr/share/keyrings/nvidia-container-toolkit-keyring.gpg] https://nvidia.github.io/libnvidia-container/stable/deb/$(ARCH) /
EOF
sudo chroot /mnt/image /usr/bin/apt update
sudo chroot /mnt/image /usr/bin/apt install -y nvidia-container-toolkit

# Vulkan loader
sudo chroot /mnt/image /usr/bin/apt install -y libvulkan1

# Wayland-server needed to have Nvidia driver fail gracefully when attempting to
# use the EGL API on GCE instances without a GPU.
sudo chroot /mnt/image /usr/bin/apt install -y libwayland-server0

# Clean up the builder's version of resolv.conf
sudo rm /mnt/image/etc/resolv.conf

# Make sure the image has /var/empty, and allow unprivileged_userns_clone for
# minijail process sandboxing
sudo chroot /mnt/image /usr/bin/mkdir -p /var/empty
sudo tee /mnt/image/etc/sysctl.d/80-nsjail.conf >/dev/null <<EOF
kernel.unprivileged_userns_clone=1
EOF

# Let crosvm --hugepages back guest RAM with 2 MiB pages. defer avoids
# direct-compaction stalls when many VMs run on a fragmented host.
sudo mkdir -p /mnt/image/etc/tmpfiles.d
sudo tee /mnt/image/etc/tmpfiles.d/cuttlefish-thp.conf >/dev/null <<EOF
w- /sys/kernel/mm/transparent_hugepage/shmem_enabled - - - - advise
w- /sys/kernel/mm/transparent_hugepage/defrag - - - - defer
EOF

expected_grub_params=()

# Problem: On N4D (AMD Zen 5) VMs, Linux 6.12 (6.12.49 and later, as in
# Debian 13) mitigates SRSO (CVE-2023-20569) with an IBPB on every VMEXIT,
# which makes nested Cuttlefish boots significantly slower. Linux 6.1
# (Debian 12) reports these CPUs as not affected. GCE does not expose the
# cheaper BpSpecReduce mitigation to N4D guests.
# Workaround: Disable the SRSO mitigation on images with Linux 6.12 or newer.
# This assumes each host serves a single user or test; hosts shared by
# different users or tests (e.g. bare metal) should delete the drop-in, run
# update-grub and reboot (or do this while building a derived image).
# Trade-offs and measurements: b/578987884.
# TODO(b/578987884): Remove once GCE exposes BpSpecReduce (CPUID 0x80000021
# EAX[31]) to N4D guests, so that the kernel selects "Mitigation: Reduced
# Speculation" instead.
if [[ "${arch}" == "amd64" ]] && dpkg --compare-versions "${kmodver_begin}" ge 6.12; then
  sudo mkdir -p /mnt/image/etc/default/grub.d
  sudo tee /mnt/image/etc/default/grub.d/90_cuttlefish_srso.cfg >/dev/null <<'EOF'
# Added by Cuttlefish tools/baseimage to disable the SRSO mitigation; see
# b/578987884. Hosts shared by different users or tests need it: delete
# this file, run update-grub and reboot.
GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT spec_rstack_overflow=off"
EOF
  expected_grub_params+=("spec_rstack_overflow=off")
else
  echo "Skipping the SRSO drop-in (arch ${arch}, kernel ${kmodver_begin})"
fi

# Problem: Since Linux 6.17, CONFIG_DAMON_STAT_ENABLED_DEFAULT defaults to y
# whenever CONFIG_DAMON_STAT=y (including Debian 13 backports such as 7.3.4).
# Its kdamond thread periodically clears and checks guest-RAM accessed bits via
# mmu_notifier_clear_young and mmu_notifier_test_young (down to a 5 ms sampling
# interval under load), causing severe stalls on nested-virtualization GCE
# x86_64 Cuttlefish hosts and unnecessary kvm->mmu_lock write-lock contention
# on arm64 KVM hosts.
# Workaround: Disable DAMON_STAT at boot via damon_stat.enabled=0 on images
# whose kernel enables it by default. It only populates unused root-readable
# sysfs metrics and can still be enabled at runtime via
# /sys/module/damon_stat/parameters/enabled. To revert permanently, delete the
# drop-in, run update-grub and reboot.
# Measurements: b/599425329.
# TODO(b/599425329): Remove once Debian disables
# CONFIG_DAMON_STAT_ENABLED_DEFAULT (or upstream defaults it to n).
kconfig="/mnt/image/boot/config-${kmodver_begin}"
if ! sudo test -f "${kconfig}" || ! sudo test -r "${kconfig}"; then
  echo "Kernel config ${kconfig} is missing or unreadable; cannot check CONFIG_DAMON_STAT_ENABLED_DEFAULT"
  exit 1
fi
if sudo grep -qx 'CONFIG_DAMON_STAT=y' "${kconfig}" &&
  sudo grep -qx 'CONFIG_DAMON_STAT_ENABLED_DEFAULT=y' "${kconfig}"; then
  sudo mkdir -p /mnt/image/etc/default/grub.d
  sudo tee /mnt/image/etc/default/grub.d/90_cuttlefish_damon_stat.cfg >/dev/null <<'EOF'
# Added by Cuttlefish tools/baseimage to disable DAMON_STAT at boot; see
# b/599425329. Re-enable at runtime via
# /sys/module/damon_stat/parameters/enabled, or delete this file, run
# update-grub and reboot to revert permanently.
GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT damon_stat.enabled=0"
EOF
  expected_grub_params+=("damon_stat.enabled=0")
else
  echo "Skipping the DAMON_STAT drop-in (kernel ${kmodver_begin}, not enabled by default)"
fi

if ((${#expected_grub_params[@]} > 0)); then
  sudo chroot /mnt/image /usr/sbin/update-grub
  for param in "${expected_grub_params[@]}"; do
    param_regex=${param//./[.]}
    if ! sudo grep -qE '^[[:space:]]*linux[[:space:]].*[[:space:]]'"${param_regex}"'([[:space:]]|$)' /mnt/image/boot/grub/grub.cfg; then
      echo "${param} is missing from /boot/grub/grub.cfg"
      exit 1
    fi
  done
fi

kmodver_end=$(query_kmodver)
echo "IMAGE ENDS WITH KERNEL: ${kmodver_end}"

if [ "${kmodver_begin}" != "${kmodver_end}" ]; then
  echo "KERNEL UPDATE DETECTED!!! ${kmodver_begin} -> ${kmodver_end}"
  echo "Use source image with kernel ${kmodver_end} installed."
  exit 1
fi

# Skip unmounting:
#  Sometimes systemd starts, making it hard to unmount
#  In any case we'll unmount cleanly when the instance shuts down
