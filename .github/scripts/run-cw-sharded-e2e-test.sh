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

# Environment: INPUT_RUNNER_INDEX, INPUT_RUNNERS_TOTAL.

set -o errexit -o pipefail

# Handle input
echo "RUNNER_INDEX: $INPUT_RUNNER_INDEX"
echo "RUNNERS_TOTAL: $INPUT_RUNNERS_TOTAL"
echo ""
if [ -z "$INPUT_RUNNER_INDEX" ]; then
  echo "Error: 'inputs.runner-index' is empty"
  exit 1
fi
if [ -z "$INPUT_RUNNERS_TOTAL" ]; then
  echo "Error: 'inputs.runners-total' is empty"
  exit 1
fi

# Run container
sudo podman info
sudo podman load --quiet -i android-cuttlefish-e2etest.tar && rm android-cuttlefish-e2etest.tar
mkdir -p -m 777 /tmp/cw_bazel
sudo podman run --name tester -d --privileged --pids-limit=8192 \
  -v /tmp/cw_bazel:/tmp/cw_bazel -v .:/src/workspace -w /src/workspace/e2etests \
  android-cuttlefish-e2etest:latest \
  /usr/sbin/init \
  "systemd.setenv=GITHUB_ACTIONS=${GITHUB_ACTIONS}" \
  "systemd.setenv=GITHUB_REPOSITORY=${GITHUB_REPOSITORY}"

# Compute tests for this runner
all_tests=$( sudo podman exec --user=testrunner tester bazel --output_user_root=/tmp/cw_bazel/output query --noshow_progress 'kind("go_test", orchestration/...) except attr(flaky, 1, //...) except attr(tags, "[\[ ]host-ready-special[,\]]", //...)' | grep -e "^\/\/" | sort )
all_tests_count=$(echo "${all_tests}" | wc --lines)
echo "ALL TESTS: ${all_tests_count}"
echo "${all_tests}"
echo ""
remainder=$(( all_tests_count % INPUT_RUNNERS_TOTAL ))
prev_runners_count=$(( INPUT_RUNNER_INDEX - 1 ))
prev_runners_count_with_plus_one=$(( prev_runners_count < remainder ? prev_runners_count : remainder ))
prev_runners_count_plain=$(( prev_runners_count - prev_runners_count_with_plus_one  ))
quotient=$(( all_tests_count / INPUT_RUNNERS_TOTAL ))
start_index=$(( (prev_runners_count_with_plus_one * (quotient + 1)) + (prev_runners_count_plain * quotient) + 1 ))
runner_tests_count=$((quotient))
if [[ ${INPUT_RUNNER_INDEX} -le ${remainder} ]]; then
  runner_tests_count=$((runner_tests_count + 1))
fi
echo "start_index: ${start_index}"
echo "runner_tests_count: ${runner_tests_count}"
runner_tests=$(echo "${all_tests}" | sed -n "${start_index},+$((runner_tests_count-1)) p")
if [ -z "${runner_tests}" ]; then
  >&2 echo "runner has an empty list of tests to run"
  exit 1
fi
echo "RUNNER TESTS"
echo "${runner_tests}"

# Run tests
targets=( $(echo ${runner_tests}) )
for t in "${targets[@]}"; do
  echo "running test: ${t}"
  sudo podman rm -f tester
  sudo podman run --name tester -d  --privileged --pids-limit=8192 -v /tmp/cw_bazel:/tmp/cw_bazel -v .:/src/workspace -w /src/workspace/e2etests android-cuttlefish-e2etest:latest
  sudo podman exec --user=testrunner tester bazel --output_user_root=/tmp/cw_bazel/output test --sandbox_writable_path=/home/testrunner $t
done
