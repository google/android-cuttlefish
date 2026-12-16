#!/usr/bin/env bash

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

# Environment: INPUTS_DEPLOY_CHANNEL, INPUTS_PATH, INPUTS_ARCH,
#              INPUTS_DEBIAN_VERSION.

set -euo pipefail
PROJECT="android-cuttlefish-artifacts"
PACKAGES=(
  "cuttlefish-base"
  "cuttlefish-integration-gigabyte-arm64"
  "cuttlefish-metrics"
  "cuttlefish-orchestration"
  "cuttlefish-user"
  "cuttlefish-podcvd"
)

# Finds the first Artifact Registry file path matching a deb package.
# Arguments:
#   repo: Artifact Registry APT repository name.
#   pkg: Debian package name.
#   ver: Debian package version.
#   arch: Debian architecture (e.g. amd64, arm64).
find_deb() {
  local repo="$1"
  local pkg="$2"
  local ver="$3"
  local arch="$4"
  gcloud --project="${PROJECT}" artifacts files list \
    --location=us --repository="${repo}" \
    --package="${pkg}" --version="${ver}" \
    --filter="name~_${arch}_[0-9a-f]+\.deb\$" \
    --format="value(name)" \
    | awk 'NR == 1 { print }'
}

# Uploads a local .deb file to the target APT repository.
# Arguments:
#   deb_path: Path to the local .deb file.
upload_deb() {
  local deb_path="$1"
  gcloud --project="${PROJECT}" artifacts apt upload "${REPO}" \
    --location=us --source="${deb_path}"
}

# Uploads built .deb packages from INPUTS_PATH, skipping any already present.
upload_local_debs() {
  local package deb pkg ver arch existing
  pushd "${INPUTS_PATH}"
  for package in "${PACKAGES[@]}"; do
    deb=$(find . -maxdepth 1 -type f -name "${package}_*.deb")
    test -f "${deb}"
    pkg=$(dpkg-deb -f "${deb}" Package)
    ver=$(dpkg-deb -f "${deb}" Version)
    arch=$(dpkg-deb -f "${deb}" Architecture)
    existing=$(find_deb "${REPO}" "${pkg}" "${ver}" "${arch}")
    if [[ -n "${existing}" ]]; then
      echo "Skipping ${pkg} ${ver} (${arch}): already exists in ${REPO}."
      continue
    fi
    upload_deb "${deb}"
  done
  popd
}

# Checks if target packages exist, promoting staged stable packages from
# android-cuttlefish-unstable when available, and sets packages-ready output.
promote_staged_debs() {
  if [[ -z "${INPUTS_DEBIAN_VERSION:-}" || -z "${INPUTS_DEPLOY_CHANNEL:-}" \
        || -z "${INPUTS_ARCH:-}" ]]; then
    echo "packages-ready=false" >> "${GITHUB_OUTPUT}"
    return
  fi

  local pkg existing staged workdir deb_path
  local missing=()
  for pkg in "${PACKAGES[@]}"; do
    existing=$(find_deb "${REPO}" "${pkg}" \
      "${INPUTS_DEBIAN_VERSION}" "${INPUTS_ARCH}")
    if [[ -z "${existing}" ]]; then
      missing+=("${pkg}")
    fi
  done
  if [[ ${#missing[@]} -eq 0 ]]; then
    echo "packages-ready=true" >> "${GITHUB_OUTPUT}"
    return
  fi
  if [[ "${INPUTS_DEPLOY_CHANNEL}" != "stable" ]]; then
    echo "packages-ready=false" >> "${GITHUB_OUTPUT}"
    return
  fi

  local -A staged_files=()
  for pkg in "${missing[@]}"; do
    staged=$(find_deb "android-cuttlefish-unstable" "${pkg}" \
      "${INPUTS_DEBIAN_VERSION}" "${INPUTS_ARCH}")
    if [[ -z "${staged}" ]]; then
      echo "packages-ready=false" >> "${GITHUB_OUTPUT}"
      return
    fi
    staged_files["${pkg}"]="${staged}"
  done

  workdir=$(mktemp -d)
  trap "rm -rf $(printf '%q' "${workdir}")" EXIT
  for pkg in "${missing[@]}"; do
    deb_path="${workdir}/${pkg}_${INPUTS_DEBIAN_VERSION}_${INPUTS_ARCH}.deb"
    gcloud --project="${PROJECT}" artifacts files download \
      "${staged_files[${pkg}]}" \
      --location=us --repository="android-cuttlefish-unstable" \
      --destination="${workdir}" --local-filename="$(basename "${deb_path}")"
    if [[ "$(dpkg-deb -f "${deb_path}" Package)" != "${pkg}" \
          || "$(dpkg-deb -f "${deb_path}" Version)" \
             != "${INPUTS_DEBIAN_VERSION}" \
          || "$(dpkg-deb -f "${deb_path}" Architecture)" \
             != "${INPUTS_ARCH}" ]]; then
      echo "Downloaded deb metadata mismatch for ${deb_path}" >&2
      exit 1
    fi
    upload_deb "${deb_path}"
  done
  echo "packages-ready=true" >> "${GITHUB_OUTPUT}"
}

if [[ "${INPUTS_DEPLOY_CHANNEL}" == "stable" ]]; then
  REPO="android-cuttlefish"
else
  REPO="android-cuttlefish-${INPUTS_DEPLOY_CHANNEL}"
fi

if [[ -n "${INPUTS_PATH:-}" ]]; then
  upload_local_debs
else
  promote_staged_debs
fi
