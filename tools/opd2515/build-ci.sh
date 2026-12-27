#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

source_root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
output_root=$(realpath -m -- "${1:?Pass an out-of-tree build directory}")
export ARCH=arm64
export CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
export KBUILD_BUILD_VERSION=193
# Match archive builds even when CI checks out a non-tagged Git commit.
export LOCALVERSION=
jobs=${JOBS:-$(nproc)}
dtb=arch/arm64/boot/dts/qcom/molokai-oppo-ivy.dtb

mkdir -p "$output_root/$(dirname "$dtb")"
config="$output_root/.config"
cp "$source_root/arch/arm64/configs/opd2515_defconfig" "$config"
"$source_root/scripts/config" --file "$config" \
    --set-str EXTRA_FIRMWARE "" \
    --set-str EXTRA_FIRMWARE_DIR "" \
    --set-str INITRAMFS_SOURCE ""

# The runtime board tree represents the overlay stack used for the #184 test.
dtc -q -I dts -O dtb -o "$output_root/$dtb" \
    "$source_root/tools/opd2515/verified-board.dts"
"$source_root/tools/opd2515/check-board.sh" "$output_root/$dtb"

make_args=(make -C "$source_root" "O=$output_root")
"${make_args[@]}" olddefconfig
# Check the resolved config. The initramfs still packages uinput.ko for touch.
"$source_root/tools/opd2515/check-armada-config.sh" "$config"
grep -Fxq CONFIG_OPD2515_ICC_BOOT_QUIRKS=y "$config"
grep -Fxq '# CONFIG_OPD2515_VISUAL_ENTRY is not set' "$config"
"${make_args[@]}" -o "$dtb" -j"$jobs" Image modules
base_version=$("${make_args[@]}" -s --no-print-directory kernelversion)
suffix=$(sed -n 's/^CONFIG_LOCALVERSION="\(.*\)"$/\1/p' "$config")
release=$(<"$output_root/include/config/kernel.release")
if [[ -z "$suffix" || "$release" != "$base_version$suffix" ]]; then
    echo "Expected kernel release $base_version$suffix, got $release" >&2
    exit 1
fi
mapfile -t built_modules < "$output_root/modules.order"
printf 'In-tree modules built: %s\n' "${#built_modules[@]}"
for module in \
    sound/core/seq/snd-seq.ko \
    sound/core/snd-seq-device.ko \
    sound/core/seq/snd-seq-midi.ko \
    sound/core/seq/snd-seq-midi-event.ko \
    drivers/iio/industrialio-configfs.ko \
    drivers/iio/industrialio-sw-trigger.ko \
    drivers/iio/trigger/iio-trig-hrtimer.ko \
    drivers/net/usb/rndis_host.ko \
    drivers/net/usb/cdc_ether.ko \
    fs/erofs/erofs.ko \
    fs/smb/client/cifs.ko \
    fs/exfat/exfat.ko \
    drivers/net/wireguard/wireguard.ko \
    net/netfilter/nf_tables.ko \
    net/netfilter/nft_ct.ko \
    net/netfilter/nft_fib_inet.ko \
    net/netfilter/nft_masq.ko \
    net/netfilter/nft_redir.ko \
    fs/ntfs3/ntfs3.ko \
    fs/binfmt_misc.ko \
    drivers/input/misc/uinput.ko \
    drivers/input/joydev.ko \
    drivers/input/joystick/xpad.ko \
    drivers/hid/hid-nintendo.ko \
    drivers/hid/hid-playstation.ko \
    drivers/hid/hid-sony.ko \
    drivers/hid/hid-steam.ko \
    net/bluetooth/rfcomm/rfcomm.ko \
    drivers/bluetooth/btbcm.ko \
    drivers/bluetooth/btqca.ko \
    drivers/bluetooth/hci_uart.ko \
    drivers/gpu/drm/msm/msm.ko \
    drivers/gpu/drm/panel/panel-novatek-nt37801.ko \
    drivers/input/touchscreen/goodix_berlin_core.ko \
    drivers/remoteproc/qcom_q6v5_pas.ko \
    drivers/usb/typec/ucsi/ucsi_glink.ko \
    drivers/power/supply/qcom_battmgr.ko; do
    test -s "$output_root/$module"
done

# Build supplementary modules in a disposable copy of their sources.
external="$output_root/opd2515-external"
"$source_root/tools/opd2515/stage-external.sh" "$external"
"${make_args[@]}" "M=$external/wifi" CONFIG_ATH12K_AHB=y \
    KCFLAGS=-DCONFIG_ATH12K_AHB=1 -j"$jobs" modules
test -s "$external/wifi/ath12k.ko"
test -s "$external/wifi/wifi7/ath12k_wifi7.ko"
for module in splash speaker-id speaker-card speaker-fe speaker-lpass; do
    "${make_args[@]}" "M=$external/$module" -j"$jobs" modules
done

artifacts="$output_root/artifacts"
mkdir -p "$artifacts"
# Keep the exact in-tree modules from this job, without the runner's build link.
stage=$(mktemp -d "$output_root/modules-stage.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
"${make_args[@]}" INSTALL_MOD_PATH="$stage" INSTALL_MOD_STRIP=1 modules_install
tree="$stage/lib/modules/$release"
test -s "$tree/modules.dep.bin"
test -s "$tree/modules.alias.bin"
test "$(find "$tree/kernel" -type f -name '*.ko' -printf . | wc -c)" -eq "${#built_modules[@]}"
[[ "$(modinfo -F vermagic "$tree/kernel/fs/exfat/exfat.ko")" == "$release "* ]]
tar -C "$stage" --sort=name --owner=0 --group=0 --numeric-owner --mtime=@0 \
    --mode='u=rwX,go=rX' --exclude="lib/modules/$release/build" \
    -cf - "lib/modules/$release" | xz -T2 -3 > "$artifacts/kernel-modules.tar.xz"

filename=$(basename "$dtb")
install -m 0644 "$output_root/arch/arm64/boot/Image" "$artifacts/Image"
install -m 0644 "$output_root/$dtb" "$artifacts/$filename"
install -m 0644 "$config" "$artifacts/kernel.config"
(
    cd "$artifacts"
    sha256sum Image "$filename" kernel.config kernel-modules.tar.xz > SHA256SUMS
)
