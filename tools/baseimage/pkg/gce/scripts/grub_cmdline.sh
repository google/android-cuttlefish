#!/bin/sh

# Copyright (C) 2026 The Android Open Source Project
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

# Shared GRUB kernel command-line helper used by GCE baseimage builds
# (tools/baseimage) and the bare-metal ARM64 installer
# (gigabyte-ampere-cuttlefish-installer).
#
# Keep POSIX sh compatible (Debian /bin/sh is dash) and free of backslashes
# and backticks so gce.UploadBashScript uploads it verbatim.

set -eu

usage() {
  cat <<'EOF'
usage:
  grub_cmdline.sh kernel-version
  grub_cmdline.sh add-dropin <filename.cfg> <param> < comment-header
  grub_cmdline.sh disable-damon-stat <kernel_version> <source_label>
  grub_cmdline.sh update-and-verify <kernel_version> <param>...
EOF
}

validate_kernel_version() {
  case "$1" in
    ""|*/*|.*|*[!A-Za-z0-9._+~-]*)
      echo "error: invalid kernel version: $1" >&2
      exit 2
      ;;
  esac
}

validate_param() {
  case "$1" in
    ""|*[!A-Za-z0-9._=:/,+@-]*)
      echo "error: invalid kernel parameter: $1" >&2
      exit 2
      ;;
  esac
}

query_kernel_version() {
  if [ "$#" -ne 0 ]; then
    echo "error: kernel-version takes no arguments" >&2
    usage >&2
    exit 2
  fi
  nl='
'
  kmodver=$(
    dpkg-query -W -f='${db:Status-Status} ${Package}'"${nl}" 'linux-image-[0-9]*' 2>/dev/null |
      awk '$1 == "installed" && $2 !~ /-dbg(sym)?$/ { sub(/^linux-image-/, "", $2); sub(/-unsigned$/, "", $2); print $2 }' |
      LC_ALL=C sort -V |
      tail -n1
  )
  if [ -z "${kmodver}" ]; then
    echo "error: no installed concrete linux-image-* kernel package found" >&2
    exit 1
  fi
  echo "${kmodver}"
}

add_dropin() {
  if [ "$#" -ne 2 ]; then
    echo "error: add-dropin requires <filename.cfg> <param>" >&2
    usage >&2
    exit 2
  fi
  filename=$1
  param=$2
  case "${filename}" in
    ""|*/*|.*|*[!A-Za-z0-9._-]*)
      echo "error: invalid drop-in filename: ${filename}" >&2
      exit 2
      ;;
    *.cfg) ;;
    *)
      echo "error: drop-in filename must end with .cfg: ${filename}" >&2
      exit 2
      ;;
  esac
  validate_param "${param}"
  mkdir -p /etc/default/grub.d
  header=$(cat)
  {
    if [ -n "${header}" ]; then
      printf '%s' "${header}"
      echo
    fi
    echo 'GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT '"${param}"'"'
  } > "/etc/default/grub.d/${filename}"
}

disable_damon_stat() {
  if [ "$#" -ne 2 ]; then
    echo "error: disable-damon-stat requires <kernel_version> <source_label>" >&2
    usage >&2
    exit 2
  fi
  kmodver=$1
  source_label=$2
  validate_kernel_version "${kmodver}"
  case "${source_label}" in
    ""|*[!A-Za-z0-9._/-]*)
      echo "error: invalid source label: ${source_label}" >&2
      exit 2
      ;;
  esac
  kconfig="/boot/config-${kmodver}"
  if [ ! -f "${kconfig}" ] || [ ! -r "${kconfig}" ]; then
    echo "error: kernel config ${kconfig} is missing or unreadable; cannot check CONFIG_DAMON_STAT_ENABLED_DEFAULT" >&2
    exit 1
  fi
  if grep -qx 'CONFIG_DAMON_STAT=y' "${kconfig}" &&
    grep -qx 'CONFIG_DAMON_STAT_ENABLED_DEFAULT=y' "${kconfig}"; then
    add_dropin 90_cuttlefish_damon_stat.cfg damon_stat.enabled=0 <<EOF
# Added by Cuttlefish ${source_label} to disable DAMON_STAT at boot; see
# b/599425329. Re-enable at runtime via
# /sys/module/damon_stat/parameters/enabled, or delete this file, run
# update-grub and reboot to revert permanently.
EOF
    echo "damon_stat.enabled=0"
  else
    echo "Skipping the DAMON_STAT drop-in (kernel ${kmodver}, not enabled by default)" >&2
  fi
}

update_and_verify() {
  if [ "$#" -lt 2 ]; then
    echo "error: update-and-verify requires <kernel_version> <param>..." >&2
    usage >&2
    exit 2
  fi
  kmodver=$1
  shift
  validate_kernel_version "${kmodver}"
  for param in "$@"; do
    validate_param "${param}"
  done
  PATH="${PATH:+${PATH}:}/usr/sbin:/sbin"
  export PATH
  update-grub
  if [ ! -f /boot/grub/grub.cfg ]; then
    echo "error: /boot/grub/grub.cfg is missing after update-grub" >&2
    exit 1
  fi
  for param in "$@"; do
    if ! awk -v v="${kmodver}" -v p="${param}" '
      $1 == "linux" {
        if ($2 == "/boot/vmlinuz-" v || $2 == "/vmlinuz-" v) {
          for (i = 3; i <= NF; i++) {
            if ($i == p) {
              found = 1
            }
          }
        }
        exit
      }
      END { exit !found }
    ' /boot/grub/grub.cfg; then
      echo "error: ${param} is missing from /boot/grub/grub.cfg for kernel ${kmodver}" >&2
      exit 1
    fi
  done
}

if [ "$#" -lt 1 ]; then
  usage >&2
  exit 2
fi

cmd=$1
shift
case "${cmd}" in
  kernel-version)
    query_kernel_version "$@"
    ;;
  add-dropin)
    add_dropin "$@"
    ;;
  disable-damon-stat)
    disable_damon_stat "$@"
    ;;
  update-and-verify)
    update_and_verify "$@"
    ;;
  -h|--help)
    usage
    ;;
  *)
    echo "error: unknown command: ${cmd}" >&2
    usage >&2
    exit 2
    ;;
esac
