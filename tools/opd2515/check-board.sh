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
# This board has one HCI window, no separately verified MCQ resource.
# Revisit the legacy queue policy if that hardware description changes.
ufs=/soc@0/ufs@1d84000
[[ "$(fdtget -tx "$board" "$ufs" reg)" == '0 1d84000 0 3000' ]]
[[ -z "$(fdtget -d '' -ts "$board" "$ufs" reg-names)" ]]

# The DPU uses the generic component framework again. Check both ends of
# each graph edge, without depending on the compiler's phandle numbering.
require_enabled() {
    local status
    status=$(fdtget -d okay -ts "$board" "$1" status)
    [[ "$status" == okay || "$status" == ok ]]
}
check_link() {
    local from to
    require_enabled "$1"
    require_enabled "$2"
    from=$(fdtget -tx "$board" "$1" phandle)
    to=$(fdtget -tx "$board" "$2" phandle)
    [[ "$from" =~ ^[0-9a-f]+$ && "$to" =~ ^[0-9a-f]+$ && "$from" != "$to" ]]
    [[ "$from" != 0 && "$to" != 0 && "$from" != ffffffff && "$to" != ffffffff ]]
    [[ "$(fdtget -tx "$board" "$1" remote-endpoint)" == "$to" ]]
    [[ "$(fdtget -tx "$board" "$2" remote-endpoint)" == "$from" ]]
}
compatible=$(fdtget -ts "$board" / compatible)
[[ "${compatible%% *}" == oppo,opd2515 ]]
mdss=/soc@0/display-subsystem@9800000
dpu=$mdss/display-controller@9801000
dsi=$mdss/dsi@9ac0000
panel=$dsi/panel@0
for dev in /soc@0 /soc@0/gpu@3d00000 "$mdss" "$dpu" "$dsi" "$panel"; do
    require_enabled "$dev"
done
[[ "$(fdtget -ts "$board" "$panel" compatible)" == oppo,xn254-p-d-a0040 ]]
check_link "$dpu/ports/port@0/endpoint" "$dsi/ports/port@0/endpoint"
check_link "$dsi/ports/port@1/endpoint" "$panel/port/endpoint"
