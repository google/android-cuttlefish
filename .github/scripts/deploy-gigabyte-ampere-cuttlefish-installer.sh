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

# Environment: INPUTS_DEPLOY_CHANNEL, INPUTS_IMAGE_VERSION, INPUTS_PATH.

set -euo pipefail
if [[ -z "${INPUTS_IMAGE_VERSION}" ]]; then
  echo "image-version must be non-empty" >&2
  exit 1
fi
if [[ -z "${INPUTS_DEPLOY_CHANNEL}" ]]; then
  echo "deploy-channel must be non-empty" >&2
  exit 1
fi
COMMON_ARGS=(
  --location=us
  --project="android-cuttlefish-artifacts"
  --repository="gigabyte-ampere-server-installer"
  --package="debian-installer"
)

EXISTING=$(gcloud artifacts files list "${COMMON_ARGS[@]}" \
  --version="${INPUTS_IMAGE_VERSION}" --format="value(name)")

if [[ -n "${EXISTING}" ]]; then
  WORKDIR=$(mktemp -d)
  trap 'rm -rf "${WORKDIR}"' EXIT
  gcloud artifacts generic download "${COMMON_ARGS[@]}" \
    --version="${INPUTS_IMAGE_VERSION}" --destination="${WORKDIR}"
  ISO=$(find "${WORKDIR}" -type f -name '*.iso.xz')
else
  ISO=$(find "${INPUTS_PATH}" -type f -name '*.iso.xz')
  gcloud artifacts generic upload "${COMMON_ARGS[@]}" \
    --version="${INPUTS_IMAGE_VERSION}" --source="${ISO}"
fi
test -f "${ISO}"

gcloud artifacts versions delete "${INPUTS_DEPLOY_CHANNEL}" \
  "${COMMON_ARGS[@]}" --quiet || true
gcloud artifacts generic upload "${COMMON_ARGS[@]}" \
  --version="${INPUTS_DEPLOY_CHANNEL}" --source="${ISO}"
