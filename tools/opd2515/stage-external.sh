#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

if [[ $# != 1 ]]; then
    printf 'Usage: %s NEW_EXTERNAL_MODULE_DIRECTORY\n' "$0" >&2
    exit 2
fi

here=$(cd -- "$(dirname -- "$0")" && pwd)
source_root=$(cd -- "$here/../.." && pwd)
output=$1
mkdir -p -- "$output"
cp -a -- "$source_root/drivers/staging/opd2515/." "$output/"
upstream="$source_root/sound/soc/qcom/qdsp6"
for path in speaker-apm/audioreach.c speaker-apm/q6apm.c speaker-apm/topology.c \
    speaker-fe/q6apm-dai.c speaker-lpass/q6apm-lpass-dais.c; do
    install -m 0644 -- "$upstream/${path##*/}" "$output/$path"
done
patch --batch --forward --fuzz=0 -p1 -d "$output" < "$here/speaker-feedback.patch"

# Reconstruct only the ath12k sources used by the WCN7750 companion.
# Do not pick up Kbuild output from an in-tree build.
ath12k="$source_root/drivers/net/wireless/ath/ath12k"
wifi="$output/wifi"
mkdir -p -- "$wifi/wifi7"
for file in "$ath12k"/{Makefile,*.[ch]}; do
    install -m 0644 -- "$file" "$wifi/"
done
install -m 0644 -- "$ath12k"/wifi7/{Makefile,*.[ch]} "$wifi/wifi7/"
# Apply the upstream series before board quirks.
series="$here/armada-ath12k"
while IFS= read -r file; do
    patch --batch --forward --fuzz=0 --no-backup-if-mismatch -p6 -d "$wifi" < "$series/$file"
done < "$series/series"
patch --batch --forward --fuzz=0 -p1 -d "$wifi" < "$here/wcn7750.patch"
