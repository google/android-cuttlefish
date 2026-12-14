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

# Environment: INPUTS_DEPLOY_CHANNEL, INPUTS_PATH.

set -euo pipefail
PACKAGES=(
  "cuttlefish-base"
  "cuttlefish-integration-gigabyte-arm64"
  "cuttlefish-metrics"
  "cuttlefish-orchestration"
  "cuttlefish-user"
  "cuttlefish-podcvd"
)

if [[ "${INPUTS_DEPLOY_CHANNEL}" == "stable" ]]; then
  REPO=android-cuttlefish
else
  REPO="android-cuttlefish-${INPUTS_DEPLOY_CHANNEL}"
fi

pushd "${INPUTS_PATH}"
for package in "${PACKAGES[@]}"; do
  DEB=$(find . -maxdepth 1 -type f -name "${package}_*.deb")
  test -f "${DEB}"
  PKG=$(dpkg-deb -f "${DEB}" Package)
  VER=$(dpkg-deb -f "${DEB}" Version)
  ARCH=$(dpkg-deb -f "${DEB}" Architecture)
  EXISTING=$(gcloud --project=android-cuttlefish-artifacts artifacts files list \
    --location=us --repository="${REPO}" \
    --package="${PKG}" --version="${VER}" \
    --filter="name~_${ARCH}_[0-9a-f]+\.deb\$" \
    --format="value(name.basename())")
  if [[ -n "${EXISTING}" ]]; then
    echo "Skipping ${PKG} ${VER} (${ARCH}): already exists in ${REPO}."
    continue
  fi
  gcloud --project=android-cuttlefish-artifacts \
    artifacts apt upload \
    "${REPO}" \
    --location=us \
    --source="${DEB}"
done
popd
