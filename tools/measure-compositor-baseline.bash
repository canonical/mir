#!/usr/bin/env bash
#
# Copyright © Canonical Ltd.
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 or 3,
# as published by the Free Software Foundation.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <http://www.gnu.org/licenses/>.

set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 PATH_TO_MIR_PERFORMANCE_TESTS" >&2
    exit 2
fi

test_binary=$1
output=$(mktemp)
trap 'rm -f "$output"' EXIT

printf 'Host: %s; available CPUs: %s\n' "$(uname -sm)" "$(nproc)"

for run in 1 2 3; do
    echo "Compositor baseline run $run of 3"
    if timeout --kill-after=5s 60s xvfb-run -a -s '-screen 0 1280x1024x24' \
        env MIR_SERVER_PLATFORM_DISPLAY_LIBS=mir:x11 MIR_SERVER_LOGGING=on LIBGL_ALWAYS_SOFTWARE=1 \
        "$test_binary" --gtest_filter=CompositorPerformance.regression_test_1563287 >"$output" 2>&1; then
        cat "$output"
    else
        status=$?
        cat "$output"
        echo "Compositor baseline run $run failed with status $status" >&2
        exit "$status"
    fi
done
