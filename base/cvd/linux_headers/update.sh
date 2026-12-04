#!/bin/sh

set -e

usage() {
  echo "usage: $0 [linux-headers-common.deb]"
  exit
}

[ -z "$1" ] && usage

tmpdir="$(mktemp -d)"
rmtemp() {
  rm -rf "${tmpdir}"
  trap - EXIT
  exit
}
trap rmtemp EXIT HUP INT TERM

dpkg-deb -x "$1" "${tmpdir}"

script_dir="$(dirname $(readlink -f "$0"))"
include_dir=$(echo "${tmpdir}/usr/src/linux-headers-*/include")

cd ${include_dir}
find -type f -not -name Kbuild | colrm 1 2 | grep $(echo "
^uapi/linux/if_link.h$\|
^uapi/linux/netfilter/nf_tables.h$\|
^uapi/linux/netlink.h$\|
^uapi/linux/nl80211.h$\|
^uapi/linux/v4l2-common.h$\|
^uapi/linux/v4l2-controls.h$\|
^uapi/linux/videodev2.h$
" | tr -d '\n') | while IFS= read -r line; do
  mkdir -p "${script_dir}/$(dirname ${line})"
  tmpfile="${tmpdir}/$(basename "${line}").tmp"
  # Replicate the behavior of the Linux kernel's "make headers_install"
  # (scripts/headers_install.sh) to strip kernel-only annotations and
  # #ifdef __KERNEL__ sections for user-space consumption.
  sed -E -e '
    s/([[:space:](])(__user|__force|__iomem)[[:space:]]/\1/g
    s/__attribute_const__([[:space:]]|$)/\1/g
    s@^#include <linux/compiler.h>@@
    s/(^|[^a-zA-Z0-9])__packed([^a-zA-Z0-9_]|$)/\1__attribute__((packed))\2/g
    s/(^|[[:space:](])(inline|asm|volatile)([[:space:](]|$)/\1__\2__\3/g
    s@#(ifndef|define|endif[[:space:]]*/[*])[[:space:]]*_UAPI@#\1 @
  ' "$line" > "${tmpfile}"
  unifdef -U__KERNEL__ -D__EXPORTED_HEADERS__ "${tmpfile}" > "${script_dir}/${line}" || [ $? -eq 1 ]
done
