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

# Environment: INPUTS_DEPLOY_CHANNEL, INPUTS_UPDATE_CHANNEL_TAG, NEEDS_SET_VARIABLES_OUTPUTS_IMAGE_VERSION.

set -euo pipefail
TAG="${NEEDS_SET_VARIABLES_OUTPUTS_IMAGE_VERSION}"
if [[ -z "${TAG}" ]]; then
  echo "image-version must be non-empty" >&2
  exit 1
fi
if [[ -z "${INPUTS_DEPLOY_CHANNEL}" ]]; then
  echo "deploy-channel must be non-empty" >&2
  exit 1
fi
PROJECT="android-cuttlefish-artifacts"
REPO="cuttlefish-orchestration"

get_tag_digest() {
  gcloud artifacts tags list \
    --location=us --project="${PROJECT}" --repository="${REPO}" --package="$1" \
    --filter="name=\"projects/${PROJECT}/locations/us/repositories/${REPO}/packages/$1/tags/$2\"" \
    --format="value(version.basename())"
}

for IMAGE_NAME in cuttlefish-orchestration cuttlefish-orchestration-with-metrics; do
  IMAGE="us-docker.pkg.dev/${PROJECT}/${REPO}/${IMAGE_NAME}"
  COMMON_ARGS=(--location=us --project="${PROJECT}" --repository="${REPO}" --package="${IMAGE_NAME}")
  TARGET_DIGEST=$(get_tag_digest "${IMAGE_NAME}" "${TAG}")

  if [[ -z "${TARGET_DIGEST}" ]]; then
    docker manifest create "${IMAGE}:${TAG}" \
      --amend "${IMAGE}:${TAG}-amd64" \
      --amend "${IMAGE}:${TAG}-arm64"
    docker manifest push "${IMAGE}:${TAG}"
    TARGET_DIGEST=$(get_tag_digest "${IMAGE_NAME}" "${TAG}")
    if [[ -z "${TARGET_DIGEST}" ]]; then
      echo "failed to resolve digest for ${IMAGE}:${TAG}" >&2
      exit 1
    fi
  fi

  if [[ "${INPUTS_UPDATE_CHANNEL_TAG:-true}" != "true" ]]; then
    continue
  fi

  CHANNEL_DIGEST=$(get_tag_digest "${IMAGE_NAME}" "${INPUTS_DEPLOY_CHANNEL}")
  if [[ "${CHANNEL_DIGEST}" == "${TARGET_DIGEST}" ]]; then
    continue
  elif [[ -n "${CHANNEL_DIGEST}" ]]; then
    gcloud artifacts tags update "${INPUTS_DEPLOY_CHANNEL}" "${COMMON_ARGS[@]}" --version="${TARGET_DIGEST}"
  else
    gcloud artifacts tags create "${INPUTS_DEPLOY_CHANNEL}" "${COMMON_ARGS[@]}" --version="${TARGET_DIGEST}"
  fi
done
