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
# Keep free of backslashes and backticks (gce.UploadBashScript strips them).

nvidia_arch=$(uname -m)
case "${nvidia_arch}" in
  x86_64) arch=amd64 ;;
  aarch64) arch=arm64 ;;
  *)
    echo "error: unsupported architecture: ${nvidia_arch}" >&2
    exit 1
    ;;
esac

# usage: $0 [--kernel-version <version>] [--kernel-module-type <open|proprietary>] [--dry-run]
#
# Installs the NVIDIA driver for the given kernel version (or the installed
# concrete kernel package if --kernel-version is omitted).
#
# With --dry-run, only tests that the driver's kernel modules build against the
# target kernel version (e.g. 6.12.118+deb13-cloud-amd64) and exits. The driver
# is not installed.
usage() {
  echo "usage: $0 [--kernel-version <version>] [--kernel-module-type <open|proprietary>] [--dry-run]"
}

dry_run=false
kmodver=""
kernel_module_type=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --dry-run)
      dry_run=true
      shift
      ;;
    --kernel-version)
      if [[ $# -lt 2 || -z "$2" || "$2" == -* ]]; then
        echo "error: --kernel-version requires a value" >&2
        usage >&2
        exit 2
      fi
      kmodver=$2
      shift 2
      ;;
    --kernel-version=*)
      kmodver=${1#*=}
      if [[ -z "${kmodver}" ]]; then
        echo "error: --kernel-version requires a value" >&2
        usage >&2
        exit 2
      fi
      shift
      ;;
    --kernel-module-type)
      if [[ $# -lt 2 || -z "$2" || "$2" == -* ]]; then
        echo "error: --kernel-module-type requires a value" >&2
        usage >&2
        exit 2
      fi
      kernel_module_type=$2
      shift 2
      ;;
    --kernel-module-type=*)
      kernel_module_type=${1#*=}
      if [[ -z "${kernel_module_type}" ]]; then
        echo "error: --kernel-module-type requires a value" >&2
        usage >&2
        exit 2
      fi
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "error: unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [[ -n "${kmodver}" && ! "${kmodver}" =~ ^[0-9]+[.][0-9]+[.][0-9]+[a-z0-9.+-]*-${arch}$ ]]; then
  echo "error: invalid --kernel-version for ${arch}: ${kmodver}" >&2
  usage >&2
  exit 2
fi

if [[ -n "${kernel_module_type}" && "${kernel_module_type}" != "open" && "${kernel_module_type}" != "proprietary" ]]; then
  echo "error: invalid --kernel-module-type: ${kernel_module_type} (expected open or proprietary)" >&2
  usage >&2
  exit 2
fi

set -x

# NVIDIA driver needs dkms which requires /dev/fd
if [ ! -d /dev/fd ]; then
  ln -s /proc/self/fd /dev/fd
fi

if [[ -z "${kmodver}" ]]; then
  # Query the installed concrete kernel package version on disk rather than the metapackage
  kmodver=$(dpkg -l | awk '$1 == "ii" && $2 ~ /^linux-image-[0-9]/ { sub(/^linux-image-/, "", $2); print $2 }' | sort -V | tail -n1)
  if [[ -z "${kmodver}" ]]; then
    echo "error: no installed concrete linux-image-* kernel package found" >&2
    exit 1
  fi
fi

# Dependencies for nvidia-installer. Skip linux-headers if the pinned headers
# are already installed (e.g. from a snapshot source not in
# /etc/apt/sources.list.d/). A dry run only compiles kernel modules, so it
# skips recommended packages that could pull in another kernel.
apt_flags=(-y -o Acquire::Retries=5)
if [[ "${dry_run}" == "true" ]]; then
  apt_flags+=(--no-install-recommends)
fi
apt_pkgs=(
  ca-certificates
  curl
  dkms
  gcc
  make
  libglvnd-dev
  libc6-dev
  pkg-config
)
if [[ "$(dpkg-query -W -f='${db:Status-Status}' "linux-headers-${kmodver}" 2>/dev/null || true)" != "installed" ]]; then
  apt_pkgs+=("linux-headers-${kmodver}")
fi
DEBIAN_FRONTEND=noninteractive apt-get install "${apt_flags[@]}" "${apt_pkgs[@]}"

nvidia_version=580.196.07
nvidia_installer_name=NVIDIA-Linux-${nvidia_arch}-${nvidia_version}

if [[ "${dry_run}" == "true" ]]; then
  # A dry run runs once per candidate kernel from the caller's workdir so
  # select_default_kernel.sh can reuse and later clean up the unpacked tree.
  nvidia_installer_dir=./${nvidia_installer_name}
  nvidia_installer_run=./${nvidia_installer_name}.run
else
  workdir=$(mktemp -d)
  trap 'if [[ -n "${workdir:-}" && -d "${workdir}" ]]; then rm -rf "${workdir}"; fi' EXIT
  nvidia_installer_dir=${workdir}/${nvidia_installer_name}
  nvidia_installer_run=${workdir}/${nvidia_installer_name}.run
fi

if [[ ! -x "${nvidia_installer_dir}/nvidia-installer" ]]; then
  curl -fsSL --retry 7 --retry-all-errors -o "${nvidia_installer_run}" "https://us.download.nvidia.com/tesla/${nvidia_version}/${nvidia_installer_name}.run"
  chmod a+x "${nvidia_installer_run}"
  rm -rf "${nvidia_installer_dir}"
  "${nvidia_installer_run}" -x --target "${nvidia_installer_dir}"
fi

if [[ "${dry_run}" == "true" ]]; then
  # The driver ships two sets of kernel modules: proprietary ones in "kernel"
  # and open-source ones in "kernel-open". Build the requested set (or the set
  # nvidia-installer would install on this machine).
  if [[ -n "${kernel_module_type}" ]]; then
    module_type=${kernel_module_type}
  else
    module_type=$("${nvidia_installer_dir}/nvidia-installer" --print-recommended-kernel-module-type)
  fi
  if [[ "${module_type}" == "open" ]]; then
    module_source_dir=${nvidia_installer_dir}/kernel-open
  else
    module_source_dir=${nvidia_installer_dir}/kernel
  fi

  # These are the commands DKMS runs to build the modules for a kernel.
  make -C "${module_source_dir}" KERNEL_UNAME="${kmodver}" clean
  make -C "${module_source_dir}" -j"$(nproc)" KERNEL_UNAME="${kmodver}" modules
  exit 0
fi

installer_flags=(
  --silent
  --no-backup
  --no-wine-files
  --install-libglvnd
  --dkms
  -k "${kmodver}"
)
if [[ "${nvidia_arch}" == "x86_64" ]]; then
  installer_flags+=(--no-install-compat32-libs)
fi
if [[ -n "${kernel_module_type}" ]]; then
  installer_flags+=("--kernel-module-type=${kernel_module_type}")
fi
if [[ "${kmodver}" != "$(uname -r)" ]]; then
  installer_flags+=(--no-nouveau-check)
fi
# nvidia-installer looks up bundled files (e.g. kernel-open) relative to $PWD.
(
  cd "${nvidia_installer_dir}"
  ./nvidia-installer "${installer_flags[@]}"
)
# Blacklist nouveau so it cannot claim a physical GPU before nvidia on reboot
# (Debian's nvidia-driver did this via nvidia-kernel-support; the .run
# installer only writes a blacklist when nouveau is already loaded).
mkdir -p /etc/modprobe.d
cat > /etc/modprobe.d/nvidia-blacklists-nouveau.conf <<'EOF'
blacklist nouveau
options nouveau modeset=0
EOF
if command -v update-initramfs >/dev/null 2>&1 && [[ -f "/boot/initrd.img-${kmodver}" ]]; then
  update-initramfs -u -k "${kmodver}"
fi
