#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail

source_root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
output_root=$(realpath -m -- "${1:?Pass an out-of-tree build directory}")
export ARCH=arm64
export CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
export KBUILD_BUILD_VERSION=190
jobs=${JOBS:-$(nproc)}
dtb=arch/arm64/boot/dts/qcom/molokai-oppo-ivy.dtb

mkdir -p "$output_root/$(dirname "$dtb")"
config="$output_root/.config"
cp "$source_root/arch/arm64/configs/opd2515_defconfig" "$config"
"$source_root/scripts/config" --file "$config" \
    --set-str EXTRA_FIRMWARE "" \
    --set-str EXTRA_FIRMWARE_DIR "" \
    --set-str INITRAMFS_SOURCE "" \
    --disable DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT \
    --enable DEBUG_INFO_NONE

# The runtime board tree represents the overlay stack used for the #184 test.
dtc -q -I dts -O dtb -o "$output_root/$dtb" \
    "$source_root/tools/opd2515/verified-board.dts"

make_args=(make -C "$source_root" "O=$output_root")
"${make_args[@]}" olddefconfig
# armada-guestos mounts two zstd-compressed SquashFS images under OverlayFS.
for option in BLK_DEV_LOOP SQUASHFS SQUASHFS_ZSTD OVERLAY_FS; do
    grep -Fxq "CONFIG_$option=y" "$config" || { echo "Missing CONFIG_$option=y" >&2; exit 1; }
done
grep -Fxq CONFIG_BINFMT_MISC=m "$config"
grep -Fxq CONFIG_NTSYNC=y "$config"
grep -Fxq CONFIG_PROC_CHILDREN=y "$config"
grep -Fxq CONFIG_HIDRAW=y "$config"
grep -Fxq CONFIG_INPUT_JOYDEV=m "$config"
grep -Fxq CONFIG_HID_MICROSOFT=y "$config"
grep -Fxq CONFIG_HID_NINTENDO=m "$config"
grep -Fxq CONFIG_HID_SONY=m "$config"
grep -Fxq CONFIG_HID_STEAM=m "$config"
grep -Fxq CONFIG_JOYSTICK_XPAD_FF=y "$config"
grep -Fxq CONFIG_JOYSTICK_XPAD_LEDS=y "$config"
grep -Fxq CONFIG_PLAYSTATION_FF=y "$config"
grep -Fxq CONFIG_SONY_FF=y "$config"
grep -Fxq CONFIG_NINTENDO_FF=y "$config"
grep -Fxq CONFIG_STEAM_FF=y "$config"
grep -Fxq CONFIG_INPUT_UINPUT=m "$config"
grep -Fxq CONFIG_HID_PLAYSTATION=m "$config"
grep -Fxq CONFIG_JOYSTICK_XPAD=m "$config"
grep -Fxq CONFIG_FW_LOADER_COMPRESS=y "$config"
grep -Fxq CONFIG_FW_LOADER_COMPRESS_XZ=y "$config"
grep -Fxq CONFIG_FW_LOADER_COMPRESS_ZSTD=y "$config"
grep -Fxq CONFIG_OPD2515_ICC_BOOT_QUIRKS=y "$config"
grep -Fxq '# CONFIG_OPD2515_VISUAL_ENTRY is not set' "$config"
"${make_args[@]}" -o "$dtb" -j"$jobs" Image modules
mapfile -t built_modules < "$output_root/modules.order"
printf 'In-tree modules built: %s\n' "${#built_modules[@]}"
for module in \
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
filename=$(basename "$dtb")
install -m 0644 "$output_root/arch/arm64/boot/Image" "$artifacts/Image"
install -m 0644 "$output_root/$dtb" "$artifacts/$filename"
install -m 0644 "$config" "$artifacts/kernel.config"
(
    cd "$artifacts"
    sha256sum Image "$filename" kernel.config > SHA256SUMS
)
