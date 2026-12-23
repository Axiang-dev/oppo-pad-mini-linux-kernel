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
