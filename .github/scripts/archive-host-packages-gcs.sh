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

# Environment: INPUTS_BUCKET, INPUTS_ARCH, INPUTS_PATH.

set -euo pipefail
if [[ "${GITHUB_REF}" != "refs/heads/main" ]]; then
  echo "refusing to archive packages from ${GITHUB_REF}: only main commits are archived" >&2
  exit 1
fi
DEST="gs://${INPUTS_BUCKET}/${GITHUB_SHA}/${INPUTS_ARCH}"

STAGING="$(mktemp -d)"
trap 'rm -rf "${STAGING}"' EXIT
PACKAGES=(
  "cuttlefish-base"
  "cuttlefish-defaults"
  "cuttlefish-integration"
  "cuttlefish-metrics"
  "cuttlefish-orchestration"
  "cuttlefish-user"
)
for package in "${PACKAGES[@]}"; do
  DEB=$(find "${INPUTS_PATH}" -maxdepth 1 -type f -name "${package}_*.deb")
  test -f "${DEB}"
  cp "${DEB}" "${STAGING}"
done
(cd "${STAGING}" && sha256sum -- *.deb > SHA256SUMS)
cat "${STAGING}/SHA256SUMS"

gcloud storage cp "${STAGING}"/*.deb "${STAGING}/SHA256SUMS" "${DEST}/"
echo -n "${GITHUB_SHA}" | gcloud storage cp - "gs://${INPUTS_BUCKET}/latest-${INPUTS_ARCH}"
echo "Archived in ${DEST}"
