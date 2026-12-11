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

# Environment: REUSE_FROM, SHARE_AS.

set -o errexit -o pipefail

TARGET_VERSION="1.28"
EXPECTED_HASH="2aa6b7024a9c9f153895c0d11ae233d3758f54844011c3a039e3e89048d01d42"
CRUN_PATH=$(which crun || echo "/usr/bin/crun")
echo "Current crun path: $CRUN_PATH"
if [ -f "$CRUN_PATH" ]; then
  echo "Current crun version:"
  $CRUN_PATH --version
fi

TEMP_CRUN=$(mktemp)
trap 'rm -f "$TEMP_CRUN"' EXIT
if [ -n "$REUSE_FROM" ]; then
  echo "Reusing shared crun binary '$REUSE_FROM'..."
  cp "$RUNNER_TEMP/shared-crun/crun" "$TEMP_CRUN"
else
  echo "Downloading crun $TARGET_VERSION..."
  curl -fsSL --retry 7 --retry-all-errors --connect-timeout 15 --max-time 60 -o "$TEMP_CRUN" \
    "https://github.com/containers/crun/releases/download/${TARGET_VERSION}/crun-${TARGET_VERSION}-linux-amd64"
fi

echo "Verifying hash..."
echo "$EXPECTED_HASH  $TEMP_CRUN" | sha256sum --check

if [ -n "$SHARE_AS" ]; then
  cp -f "$TEMP_CRUN" "$RUNNER_TEMP/crun"
fi

echo "Installing crun..."
sudo install -o root -g root -m 0755 "$TEMP_CRUN" "$CRUN_PATH"
echo "Upgraded crun version:"
$CRUN_PATH --version
