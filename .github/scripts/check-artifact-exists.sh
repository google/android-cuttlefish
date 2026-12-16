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

# Environment: INPUTS_ARTIFACT_TYPE, INPUTS_IMAGE_VERSION, INPUTS_ARCH.

set -euo pipefail
PROJECT="android-cuttlefish-artifacts"
DOCKER_REPO="cuttlefish-orchestration"
DOCKER_IMAGES=(
  "cuttlefish-orchestration"
  "cuttlefish-orchestration-with-metrics"
)

if [[ -z "${INPUTS_IMAGE_VERSION:-}" ]]; then
  echo "exists=false" >> "${GITHUB_OUTPUT}"
  exit 0
fi

case "${INPUTS_ARTIFACT_TYPE}" in
  installer)
    EXISTING=$(gcloud artifacts files list \
      --location=us --project="${PROJECT}" \
      --repository="gigabyte-ampere-server-installer" \
      --package="debian-installer" \
      --version="${INPUTS_IMAGE_VERSION}" \
      --format="value(name)")
    if [[ -n "${EXISTING}" ]]; then
      EXISTS="true"
    else
      EXISTS="false"
    fi
    ;;
  docker)
    if [[ -z "${INPUTS_ARCH:-}" ]]; then
      echo "arch is required for docker artifact checks" >&2
      exit 1
    fi
    EXISTS="true"
    for IMAGE_NAME in "${DOCKER_IMAGES[@]}"; do
      TAG_RES="projects/${PROJECT}/locations/us/repositories/${DOCKER_REPO}"
      TAG_RES+="/packages/${IMAGE_NAME}/tags"
      TAG_RES+="/${INPUTS_IMAGE_VERSION}-${INPUTS_ARCH}"
      EXISTING=$(gcloud artifacts tags list \
        --location=us --project="${PROJECT}" \
        --repository="${DOCKER_REPO}" --package="${IMAGE_NAME}" \
        --filter="name=\"${TAG_RES}\"" \
        --format="value(version.basename())")
      if [[ -z "${EXISTING}" ]]; then
        EXISTS="false"
        break
      fi
    done
    ;;
  *)
    echo "Unknown artifact-type: ${INPUTS_ARTIFACT_TYPE}" >&2
    exit 1
    ;;
esac
echo "exists=${EXISTS}" >> "${GITHUB_OUTPUT}"
