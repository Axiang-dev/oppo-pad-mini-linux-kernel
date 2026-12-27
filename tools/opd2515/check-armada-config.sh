#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Check the effective Kconfig result, including dependencies.
set -euo pipefail
config=${1:?Pass the resolved kernel .config}
[[ -s "$config" ]] || { echo "Missing config: $config" >&2; exit 1; }
failed=0
require_options() {
    local mode=$1 name
    shift
    for name in "$@"; do
        if ! grep -Fxq "CONFIG_$name=$mode" "$config"; then
            printf 'Armada requires CONFIG_%s=%s\n' "$name" "$mode" >&2
            failed=1
        fi
    done
}
# GuestOS mounts ArchLinux.sqsh and ArmadaMesa.sqsh then layers them.
require_options y BLK_DEV_LOOP SQUASHFS SQUASHFS_ZSTD OVERLAY_FS
require_options y NTSYNC PROC_CHILDREN
require_options m BINFMT_MISC
require_options y FW_LOADER_COMPRESS FW_LOADER_COMPRESS_XZ FW_LOADER_COMPRESS_ZSTD
# Keep Armada power profiles, GPU auto/manual control and thermal cooling available.
require_options y ARM_QCOM_CPUFREQ_HW CPU_FREQ_GOV_PERFORMANCE CPU_FREQ_GOV_SCHEDUTIL
require_options m CPU_FREQ_GOV_CONSERVATIVE
require_options y DEVFREQ_GOV_SIMPLE_ONDEMAND DEVFREQ_GOV_USERSPACE
require_options y CPU_FREQ_THERMAL DEVFREQ_THERMAL QCOM_TSENS
# No onboard gamepad. Keep uinput modular for the tablet touch service.
require_options y HIDRAW UHID HID_MICROSOFT JOYSTICK_XPAD_FF JOYSTICK_XPAD_LEDS \
    PLAYSTATION_FF SONY_FF NINTENDO_FF STEAM_FF
require_options m INPUT_UINPUT INPUT_JOYDEV JOYSTICK_XPAD HID_PLAYSTATION \
    HID_NINTENDO HID_SONY HID_STEAM
# SteamOS Manager needs a real tracefs instance and OOM events.
require_options y FTRACE FUNCTION_TRACER DYNAMIC_FTRACE FTRACE_SYSCALLS
require_options y TRACING EVENT_TRACING
# Removable game storage and UTF-8 filenames.
require_options y NLS_UTF8
require_options m EXFAT_FS NTFS3_FS
if ! grep -Eq '^CONFIG_CMDLINE="([^"]* )?psi=1( [^"]*)?"$' "$config"; then
    echo "Armada requires psi=1 in the built-in command line" >&2
    failed=1
fi
# Match the bootc psi=1 argument on the forced tablet command line.
require_options y PSI PSI_DEFAULT_DISABLED LRU_GEN LRU_GEN_ENABLED
require_options y TRANSPARENT_HUGEPAGE_MADVISE CMDLINE_FORCE
# Armada powerd uses per-game clamps; sched_ext needs kernel BTF.
require_options y UCLAMP_TASK UCLAMP_TASK_GROUP SCHED_CLASS_EXT DEBUG_INFO_BTF
require_options y BPF_SYSCALL BPF_JIT DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT
# Support IPv4 and IPv6 policy routing without installing any device rules.
require_options y IP_ADVANCED_ROUTER IP_MULTIPLE_TABLES IPV6_MULTIPLE_TABLES FIB_RULES
require_options y TUN
require_options m WIREGUARD
# Armada nftables, connection marks and NAT modules.
require_options y NF_CONNTRACK_MARK NF_TABLES_INET
require_options m NF_CONNTRACK NF_NAT NETFILTER_XTABLES NF_TABLES
require_options m NFT_FIB NFT_FIB_IPV4 NFT_FIB_IPV6 NFT_FIB_INET
require_options m NFT_CT NFT_NAT NFT_MASQ NFT_REDIR
require_options m NFT_REJECT NFT_REJECT_INET NFT_COMPAT NFT_LIMIT
require_options m NFT_LOG NETFILTER_XT_NAT NETFILTER_XT_TARGET_MASQUERADE NETFILTER_XT_MATCH_COMMENT
require_options m NETFILTER_XT_MATCH_MARK NETFILTER_XT_TARGET_MARK NETFILTER_XT_MATCH_MULTIPORT
# BlueZ opens RFCOMM sockets for OBEX and message profiles.
require_options m BT_RFCOMM
require_options m SND_SEQUENCER SND_SEQ_DEVICE SND_SEQ_MIDI SND_SEQ_MIDI_EVENT
require_options m IIO_CONFIGFS IIO_SW_TRIGGER IIO_HRTIMER_TRIGGER
require_options m USB_NET_RNDIS_HOST USB_NET_CDCETHER
require_options m EROFS_FS
require_options y EROFS_FS_BACKED_BY_FILE EROFS_FS_ZIP EROFS_FS_ZIP_LZMA UNICODE
require_options m CIFS
if ! grep -Fxq '# CONFIG_CIFS_ALLOW_INSECURE_LEGACY is not set' "$config"; then
    echo "OPD2515 excludes legacy SMB dialects" >&2
    failed=1
fi
exit "$failed"
