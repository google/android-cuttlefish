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

# Environment: INPUTS_DEPLOY_CHANNEL, INPUTS_IMAGE_VERSION, INPUTS_PATH,
#              INPUTS_UPDATE_CHANNEL_TAG.

set -euo pipefail
COMMON_ARGS=(
  --location=us
  --project="android-cuttlefish-artifacts"
  --repository="gigabyte-ampere-server-installer"
  --package="debian-installer"
)

get_version_hashes() {
  gcloud artifacts files list "${COMMON_ARGS[@]}" \
    --version="$1" --format="value(hashes)"
}

if [[ -z "${INPUTS_IMAGE_VERSION}" ]]; then
  echo "image-version must be non-empty" >&2
  exit 1
fi
if [[ -z "${INPUTS_DEPLOY_CHANNEL}" ]]; then
  echo "deploy-channel must be non-empty" >&2
  exit 1
fi

VERSION_HASHES=$(get_version_hashes "${INPUTS_IMAGE_VERSION}")
if [[ -n "${VERSION_HASHES}" ]]; then
  if [[ "${INPUTS_UPDATE_CHANNEL_TAG:-true}" != "true" ]]; then
    exit 0
  fi
  CHANNEL_HASHES=$(get_version_hashes "${INPUTS_DEPLOY_CHANNEL}")
  if [[ "${CHANNEL_HASHES}" == "${VERSION_HASHES}" ]]; then
    exit 0
  fi
  WORKDIR=$(mktemp -d)
  trap 'rm -rf "${WORKDIR}"' EXIT
  gcloud artifacts generic download "${COMMON_ARGS[@]}" \
    --version="${INPUTS_IMAGE_VERSION}" --destination="${WORKDIR}"
  ISO=$(find "${WORKDIR}" -type f -name '*.iso.xz')
  test -f "${ISO}"
else
  ISO=$(find "${INPUTS_PATH}" -type f -name '*.iso.xz')
  test -f "${ISO}"
  gcloud artifacts generic upload "${COMMON_ARGS[@]}" \
    --version="${INPUTS_IMAGE_VERSION}" --source="${ISO}"
  if [[ "${INPUTS_UPDATE_CHANNEL_TAG:-true}" != "true" ]]; then
    exit 0
  fi
fi

gcloud artifacts versions delete "${INPUTS_DEPLOY_CHANNEL}" \
  "${COMMON_ARGS[@]}" --quiet || true
gcloud artifacts generic upload "${COMMON_ARGS[@]}" \
  --version="${INPUTS_DEPLOY_CHANNEL}" --source="${ISO}"
