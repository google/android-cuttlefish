#!/bin/sh

# Retry helper
# Run a command up to MAX_ATTEMPTS times with a growing delay between attempts.
# Network downloads (especially from snapshot.debian.org) fail intermittently and
# a single failure here aborts the preseed late_command, which leaves the
# installer hung and the host unreachable.
MAX_ATTEMPTS=3
retry() {
    attempt=1
    while true; do
        "$@" && return 0
        status=$?
        if [ "${attempt}" -ge "${MAX_ATTEMPTS}" ]; then
            echo "retry: '$*' failed after ${attempt} attempts (exit ${status})" >&2
            return "${status}"
        fi
        echo "retry: '$*' failed (exit ${status}), attempt ${attempt}/${MAX_ATTEMPTS}; retrying" >&2
        # Repair any half-configured packages before trying again.
        DEBIAN_FRONTEND=noninteractive dpkg --configure -a || true
        sleep $((attempt * 30))
        attempt=$((attempt + 1))
    done
}
# End of Retry helper

apt-get update

# Install necessary packages
apt-get install -y debconf-utils
apt-get install -y ca-certificates
apt-get install -y wget
apt-get install -y git
apt-get install -y python3
apt-get install -y p7zip-full unzip
apt-get install -y iptables ebtables
apt-get install -y curl
apt-get install -y lsb-release
apt-get install -y gpg
apt-get install -y jq

# Adjust user groups
adduser vsoc-01 kvm
adduser vsoc-01 render
adduser vsoc-01 video

apt -o Apt::Get::Assume-Yes=true -o APT::Color=0 -o DPkgPM::Progress-Fancy=0 update

# Install kernel
DEBIAN_DISTRIBUTION="$(lsb_release -c -s)"
DEBIAN_SNAPSHOT_DIR="/root/debian-snapshot"
#apt-get install -y '^linux-image-6.1.*aosp14-linaro.*' '^linux-headers-6.1.*aosp14-linaro.*'
has_backports=$(apt-cache policy | grep "${DEBIAN_DISTRIBUTION}-backports")
# Enable ARM64 nested virtualization (KVM NV2).
#
# Note that any VHE host honors the flag, FEAT_NV2 or not. Without FEAT_NV2 KVM
# falls back to normal VHE operation. Without a GICv3-class vGIC the flag is
# fatal - KVM initialization fails and /dev/kvm never appears.
sed -i 's/GRUB_CMDLINE_LINUX_DEFAULT=\"\(.*\)\"/GRUB_CMDLINE_LINUX_DEFAULT=\"\1 kvm-arm.mode=nested\"/' /etc/default/grub
# Disable DAMON_STAT at boot (b/599425329): on >=6.17 kernels, kdamond takes
# write_lock(&kvm->mmu_lock) during aging for unused sysfs metrics. Harmless on
# older kernels (unknown dotted module params are ignored).
# TODO(b/599425329): Remove once Debian disables CONFIG_DAMON_STAT_ENABLED_DEFAULT.
mkdir -p /etc/default/grub.d || exit 1
cat > /etc/default/grub.d/90_cuttlefish_damon_stat.cfg <<'EOF' || exit 1
# Disable DAMON_STAT at boot (b/599425329). Delete, run update-grub, and reboot to revert.
GRUB_CMDLINE_LINUX_DEFAULT="$GRUB_CMDLINE_LINUX_DEFAULT damon_stat.enabled=0"
EOF
if [ x"$has_backports" != x"" ]; then
    apt install -y -t "${DEBIAN_DISTRIBUTION}-backports" linux-headers-arm64
    apt install -y -t "${DEBIAN_DISTRIBUTION}-backports" linux-image-arm64
else
    KERNEL_ABI="7.3.4+deb13-arm64"
    KERNEL_DEB_VERSION="7.3.4-1~bpo13+1"
    retry apt-get -o Dir::Etc::SourceParts="${DEBIAN_SNAPSHOT_DIR}" \
        -o APT::Get::List-Cleanup=false \
        -o Acquire::Retries=5 -o Acquire::http::Pipeline-Depth=0 -o Acquire::https::Pipeline-Depth=0 update || exit 1
    retry apt-get install -y -o Dir::Etc::SourceParts="${DEBIAN_SNAPSHOT_DIR}" \
        -o Acquire::Retries=5 -o Acquire::http::Pipeline-Depth=0 -o Acquire::https::Pipeline-Depth=0 \
        "linux-base/${DEBIAN_DISTRIBUTION}-backports" \
        "linux-image-${KERNEL_ABI}=${KERNEL_DEB_VERSION}" \
        "linux-headers-${KERNEL_ABI}=${KERNEL_DEB_VERSION}" || exit 1
    # Reconcile normal APT lists and drop temporary snapshot indexes before
    # installing subsequent packages (e.g. NVIDIA build deps).
    retry apt-get -o Acquire::Retries=5 update || exit 1
fi

# Install nVidia or AMD GPU driver
nvidia_gpu=$(lspci | grep -i nvidia)
amd_gpu=$(lspci | grep VGA | grep AMD)
if [ x"$amd_gpu" != x"" ]; then
    # # Install amd firmware
    # if [ x"$has_backports" != x"" ]; then
    #     apt-get install -y -t ${DEBIAN_DISTRIBUTION}-backports firmware-amd-graphics
    # else
    #     apt-get install -y firmware-amd-graphics
    # fi
    # sed -i 's/GRUB_CMDLINE_LINUX_DEFAULT=\"\(.*\)\"/GRUB_CMDLINE_LINUX_DEFAULT=\"\1 amdgpu.runpm=0 amdgpu.dc=0\"/' /etc/default/grub
    # dpkg-reconfigure -fnoninteractive grub-efi-arm64
    echo "AMD GPU detected — skipping GPU driver installation."
elif [ x"$nvidia_gpu" != x"" ]; then
    # Install nvidia driver
    if [ x"$has_backports" != x"" ]; then
        DEBIAN_FRONTEND=noninteractive apt-get install -y -t "${DEBIAN_DISTRIBUTION}-backports" -q --force-yes nvidia-kernel-dkms
        DEBIAN_FRONTEND=noninteractive apt-get install -y -t "${DEBIAN_DISTRIBUTION}-backports" -q --force-yes nvidia-driver
        DEBIAN_FRONTEND=noninteractive apt-get install -y -t "${DEBIAN_DISTRIBUTION}-backports" -q --force-yes firmware-misc-nonfree
    else
        INSTALL_NVIDIA_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 1
        INSTALL_NVIDIA_SH="${INSTALL_NVIDIA_DIR}/install_nvidia.sh"
        if [ ! -f "${INSTALL_NVIDIA_SH}" ]; then
            echo "NVIDIA installer helper ${INSTALL_NVIDIA_SH} is missing" >&2
            exit 1
        fi
        /usr/bin/bash "${INSTALL_NVIDIA_SH}" --kernel-version "${KERNEL_ABI}" --kernel-module-type=open || exit 1
        DEBIAN_FRONTEND=noninteractive apt-get install -y -q -o Acquire::Retries=5 firmware-misc-nonfree || exit 1
    fi
fi
# End of Install kernel

# Regenerate grub.cfg: the kernel postinst's update-grub hook only runs when a
# kernel package is actually configured, so a no-op install above would leave
# the nested-virt cmdline out of the boot menu.
if [ -e /boot/grub/grub.cfg ]; then
    update-grub || exit 1
fi

# Install android cuttlefish packages
#DEPLOY_CHANNEL=
#DEPLOY_VERSION=
has_pkg_version() {
    apt-cache madison "$1" \
        | awk -F'|' '$3 ~ /Packages[[:space:]]*$/ {gsub(/^[[:space:]]+|[[:space:]]+$/, "", $2); print $2}' \
        | grep -Fxq -- "$2"
}

curl -fsSL --retry 7 --retry-all-errors https://us-apt.pkg.dev/doc/repo-signing-key.gpg -o /etc/apt/trusted.gpg.d/artifact-registry.asc
chmod a+r /etc/apt/trusted.gpg.d/artifact-registry.asc
APT_URL="https://us-apt.pkg.dev/projects/android-cuttlefish-artifacts"
case "${DEPLOY_CHANNEL}" in
    nightly|unstable) APT_REPO="android-cuttlefish-${DEPLOY_CHANNEL}" ;;
    *) APT_REPO="android-cuttlefish" ;;
esac
echo "deb ${APT_URL} ${APT_REPO} main" | tee -a /etc/apt/sources.list.d/artifact-registry.list
retry apt-get update

INSTALL_REPO="${APT_REPO}"
TEMP_UNSTABLE_LIST=""
if [ "${DEPLOY_CHANNEL}" = "stable" ] && [ -n "${DEPLOY_VERSION}" ]; then
    for pkg in cuttlefish-base cuttlefish-user cuttlefish-orchestration cuttlefish-integration-gigabyte-arm64; do
        if ! has_pkg_version "${pkg}" "${DEPLOY_VERSION}"; then
            # Fetch staged pre-release/non-latest X.Y.Z from unstable temporarily
            # while keeping the persistent APT source on stable.
            TEMP_UNSTABLE_LIST="/etc/apt/sources.list.d/artifact-registry-unstable-temp.list"
            echo "deb ${APT_URL} android-cuttlefish-unstable main" > "${TEMP_UNSTABLE_LIST}"
            retry apt-get update
            INSTALL_REPO="android-cuttlefish-unstable"
            break
        fi
    done
fi

if [ -n "${DEPLOY_VERSION}" ]; then
    apt-get install -y cuttlefish-base="${DEPLOY_VERSION}" cuttlefish-user="${DEPLOY_VERSION}" cuttlefish-orchestration="${DEPLOY_VERSION}" -t "${INSTALL_REPO}"
    apt-mark hold cuttlefish-base cuttlefish-user cuttlefish-orchestration
else
    apt-get install -y cuttlefish-base cuttlefish-user cuttlefish-orchestration -t "${INSTALL_REPO}"
fi

adduser vsoc-01 cvdnetwork

# Install gigabyte package
if [ -n "${DEPLOY_VERSION}" ]; then
    apt -o Apt::Get::Assume-Yes=true -o APT::Color=0 -o DPkgPM::Progress-Fancy=0 -o Acquire::Retries=5 install cuttlefish-integration-gigabyte-arm64="${DEPLOY_VERSION}" -t "${INSTALL_REPO}"
    apt-mark hold cuttlefish-integration-gigabyte-arm64
else
    apt -o Apt::Get::Assume-Yes=true -o APT::Color=0 -o DPkgPM::Progress-Fancy=0 -o Acquire::Retries=5 install cuttlefish-integration-gigabyte-arm64
fi

if [ -n "${TEMP_UNSTABLE_LIST}" ]; then
    rm -f "${TEMP_UNSTABLE_LIST}"
    retry apt-get update
fi

# Extra tools
cd /root
git clone https://github.com/matthuisman/gdrivedl.git
cd -

# Use iptables-legacy
update-alternatives --set iptables /usr/sbin/iptables-legacy

# Install network manager
apt-get install -y network-manager

# Network-manager workaround
rm -f '/etc/NetworkManager/system-connections/Wired connection 1'

# Install Docker container
# Add Docker's official GPG key:
apt-get update
curl -fsSL --retry 7 --retry-all-errors https://download.docker.com/linux/debian/gpg -o /etc/apt/trusted.gpg.d/docker.asc
chmod a+r /etc/apt/trusted.gpg.d/docker.asc

# Add the repository to Apt sources:
echo \
  "deb [arch=$(dpkg --print-architecture)] https://download.docker.com/linux/debian $(. /etc/os-release && echo "$VERSION_CODENAME") stable" | \
  tee /etc/apt/sources.list.d/docker.list > /dev/null
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y -q docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
usermod -aG docker vsoc-01

# Install nvidia-container-toolkit
curl -fsSL --retry 7 --retry-all-errors https://nvidia.github.io/libnvidia-container/gpgkey | gpg --dearmor -o /etc/apt/trusted.gpg.d/nvidia-container-toolkit-keyring.gpg \
&& curl -s -L https://nvidia.github.io/libnvidia-container/stable/deb/nvidia-container-toolkit.list | \
  tee /etc/apt/sources.list.d/nvidia-container-toolkit.list
apt-get update
DEBIAN_FRONTEND=noninteractive apt-get install -y  -q --force-yes nvidia-container-toolkit
