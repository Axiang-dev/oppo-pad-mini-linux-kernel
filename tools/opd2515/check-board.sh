#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Both ranges must stay reserved even though the GPU owns the final 8 KiB.
set -euo pipefail
board=${1:?compiled board DTB}
check_range() {
    local path=/reserved-memory/$1 status
    status=$(fdtget -d okay -t s "$board" "$path" status)
    [[ "$status" == okay || "$status" == ok ]]
    fdtget "$board" "$path" no-map >/dev/null
    [[ "$(fdtget -tx "$board" "$path" reg)" == "$2" ]]
}
check_range firmware-hold@8aa00000 '0 8aa00000 0 eb9a000'
check_range gpu-microcode@9959a000 '0 9959a000 0 2000'
