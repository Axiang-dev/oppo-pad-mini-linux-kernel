#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Separate lab build only. Do not edit the shipping or native defconfig.
set -euo pipefail
here=$(cd -- "$(dirname -- "$0")/../.." && pwd)
if [[ $# != 2 ]]; then
    echo 'Usage: efi-stub-lab.sh {prepare|check} STAGED_CONFIG' >&2
    exit 2
fi
cfg=$2
[[ -f "$cfg" && ! -L "$cfg" && ! "$cfg" -ef "$here/arch/arm64/configs/opd2515_defconfig" ]]
case "$1" in
    prepare)
        grep -Fxq 'CONFIG_ARM64_BUILTIN_FDT=y' "$cfg"
        suffix=$(sed -n 's/^CONFIG_LOCALVERSION="\(.*\)"$/\1/p' "$cfg")
        [[ "$suffix" =~ ^-opd2515-maint[0-9]+$ ]]
        cmdline=$(sed -n 's/^CONFIG_CMDLINE="\(.*\)"$/\1/p' "$cfg")
        [[ "$cmdline" == rdinit=/init\ * && "$cmdline" != *efi=* && "$cmdline" != *initrd=* ]]
        # Use the boot manager's LoadFile2 initrd. CMDLINE_FORCE ignores
        # load options. Do not fall back to a stale radio file on the ESP.
        # Skip SetVirtualAddressMap and disable Linux runtime services.
        grep -Fxq 'CONFIG_INITRAMFS_SOURCE=""' "$cfg"
        "$here/scripts/config" --file "$cfg" --disable ARM64_BUILTIN_FDT --disable PSTORE_RAM \
            --undefine ARM64_BUILTIN_FDT_NAME --enable OPD2515_ICC_BOOT_QUIRKS \
            --set-str EXTRA_FIRMWARE "" --set-str EXTRA_FIRMWARE_DIR "" \
            --set-str LOCALVERSION "$suffix-efilab" \
            --set-str CMDLINE "$cmdline efi=noruntime,novamap"
        ;;
    check)
        grep -Eq '^CONFIG_LOCALVERSION="-opd2515-maint[0-9]+-efilab"$' "$cfg"
        grep -Eq '^CONFIG_CMDLINE="rdinit=/init .* efi=noruntime,novamap"$' "$cfg"
        grep -Fxq 'CONFIG_EXTRA_FIRMWARE=""' "$cfg"
        grep -Fxq '# CONFIG_ARM64_BUILTIN_FDT is not set' "$cfg"
        grep -Fxq '# CONFIG_INITRAMFS_FORCE is not set' "$cfg"
        # The native loader fences off ramoops. Do not write to that fixed
        # region in this lab before validating the firmware memory map.
        grep -Fxq '# CONFIG_PSTORE_RAM is not set' "$cfg"
        for opt in EFI EFI_STUB EFI_PARAMS_FROM_FDT BLK_DEV_INITRD \
                   OPD2515_ICC_BOOT_QUIRKS CMDLINE_FORCE IKCONFIG; do
            grep -Fxq "CONFIG_$opt=y" "$cfg" || { echo "Missing $opt" >&2; exit 1; }
        done
        if grep -Eq '^CONFIG_(ARM64_BUILTIN_FDT|INITRAMFS_FORCE|OPD2515_VISUAL_ENTRY|OPD2515_EARLY_LOG)=y$' "$cfg"; then
            echo "Unexpected built-in tree, forced initramfs or diagnostic probe" >&2
            exit 1
        fi
        ;;
    *) exit 2 ;;
esac
