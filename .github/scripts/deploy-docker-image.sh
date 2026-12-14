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

# Environment: INPUTS_ARCH, INPUTS_IMAGE_NAME, INPUTS_IMAGE_VERSION.

set -euo pipefail
if [[ -z "${INPUTS_IMAGE_VERSION}" ]]; then
  echo "image-version must be non-empty" >&2
  exit 1
fi
TAG="${INPUTS_IMAGE_VERSION}-${INPUTS_ARCH}"
REMOTE_IMAGE_TAG="us-docker.pkg.dev/android-cuttlefish-artifacts/cuttlefish-orchestration/${INPUTS_IMAGE_NAME}:${TAG}"

EXISTING=$(gcloud artifacts tags list \
  --location=us --project="android-cuttlefish-artifacts" \
  --repository="cuttlefish-orchestration" --package="${INPUTS_IMAGE_NAME}" \
  --filter="name=\"projects/android-cuttlefish-artifacts/locations/us/repositories/cuttlefish-orchestration/packages/${INPUTS_IMAGE_NAME}/tags/${TAG}\"" \
  --format="value(version.basename())")
if [[ -n "${EXISTING}" ]]; then
  echo "${REMOTE_IMAGE_TAG} already exists (${EXISTING}); skipping push."
  exit 0
fi

docker tag "${INPUTS_IMAGE_NAME}" "${REMOTE_IMAGE_TAG}"
docker push "${REMOTE_IMAGE_TAG}"
