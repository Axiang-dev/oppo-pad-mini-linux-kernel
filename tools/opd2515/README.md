# OPD2515 kernel

The [alignment plan](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/port/opd2515-armada-alignment/docs/opd2515-upstream-plan.zh-CN.md)
tracks work on `port/opd2515-armada-alignment` in both repositories.
The starting point is the **#188 test kernel** with its own module directory,
`7.4.0-rc1-opd2515-maint4`. Candidate #189 uses a separate
`7.4.0-rc1-opd2515-maint5` module directory. Candidate #190 adds GuestOS Zstd support under
`7.4.0-rc1-opd2515-maint6`. Candidate #191 uses `7.4.0-rc1-opd2515-maint7`.
Candidate #192 adds the Armada RFCOMM module under `7.4.0-rc1-opd2515-maint8`.
Candidate #193 groups changes under `7.4.0-rc1-opd2515-maint9`. It retains
RFCOMM, adds the ALSA sequencer and the InputPlumber timer trigger, and
enables Android RNDIS host networking, file-backed EROFS, Unicode and SMB
client support. The tablet excludes legacy SMB dialects. These are kernel
capabilities only. The build does not mount shares or set a USB role.

Candidate #194 uses `7.4.0-rc1-opd2515-maint10`. It separates the firmware
reservation from GPU microcode, selects the existing UFS single-doorbell
path before probing, refreshes USB power properties on OPPO charger events,
and lets a new CID notification advance a pending connector check. There
is no change to current, thermal or storage link speed limits. Check the
embedded board blob after an incremental build and retain the #193 fallback.
Keep the EFI radio handoff blob unchanged.

Candidate #195 uses `7.4.0-rc1-opd2515-maint11`. The config check covers
the governors used by Armada and thermal support. CPU and GPU policy stays
in armada-powerd. The companion initramfs starts calibrated touch based on
device and internal display readiness. Test the matching module set and
system files together. The board blob and operating points are unchanged.

Candidate #196 uses `7.4.0-rc1-opd2515-maint12`. The #195 component
list showed both DSI and GPU bound. This candidate restores the common
component code and removes the diagnostic command-mode interrupt hooks.
The remaining tear-check line settings and DSC exceptions are limited to
OPD2515. The board check verifies the enabled GPU and both directions of
the DPU–DSI–panel graph. Test cold boot, visible output and repeated wake
on hardware before drawing conclusions about intermittent corruption.

Candidate #197 uses 7.4.0-rc1-opd2515-maint13. It keeps the native
boot path and the #196 board blob. GPU probe cleanup, DSI PLL setup,
the Bluetooth firmware query and the [AudioReach series](armada-qdsp6/README.md)
belong to this candidate. Use the companion system build with per-device
speaker calibration for playback and suspend tests. Do not pair it with
the #196 module tree or label the optional EFI Stub profile as tested.

Candidate #198 uses `7.4.0-rc1-opd2515-maint14`. The owner reported
flicker and horizontal bands at desktop handoff on #197 before any
system suspend. Switching to 120 Hz did not clear the corruption.
This control restores only the DPU and DSI output paths from
[#195](https://github.com/Axiang-dev/oppo-pad-mini-linux-kernel/commit/c18a974843710d76f3065cb030ae0ce8fd62eb9d).
This includes the old command-mode interrupt hooks for comparison.
Keep them out of production. Adreno GMU, common component binding,
the panel sequence, board, wireless and audio stay at #197. Use the
same desktop stack for comparisons. On the tablet the bands persisted
at startup. After a temporary switch to hardware rendering, a display
power cycle produced colored noise at 144 Hz. Another cycle restored
the image with the same compositor and zero system suspends.

Candidate #199 uses `7.4.0-rc1-opd2515-maint15`. The XN254 command
table now includes the two delays present in the stock 60, 90, 120
and 144 Hz on-command streams. Wait 30 ms after `9d aa` and 120 ms
after `11` before sending the next command. The 238 payloads, reset
sequence, DSI rates and DSC settings are unchanged. A full panel
initialization now requests a total of 150 ms more wait time.

Keep the same compositor and refresh rate when comparing #198 and
#199. Check the first desktop frame, screen off/on and system suspend
separately. Record the renderer and suspend counters. Stop on flicker.
No tablet result is available for #199.

Candidate #200 uses `7.4.0-rc1-opd2515-maint16`. The #198 comparison
also reverted generic tear-check settings and brought back the probe
interrupts. In #200 the seven DPU files match #197. The OPD2515 keeps
its external TE writes, line selection and DSC exceptions. Other boards
use the generic configuration again. The DSI PHY stays at #199, as do
both panel waits. The host register test in the system repository
compares the tablet with #195 and the generic path with the Qualcomm
baseline across eight synthetic timings. It cannot verify a visible
frame or wake behavior. Use the same Mesa startup scripts on both sides
of a screen comparison.

The public [Preview 2 build lock](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/opd2515-rootfs-preview2/armada/opd2515-build.lock.json)
pins the earlier #184 source at `a47efd786`. These module directories are
not interchangeable. Keep the matching system and kernel revisions together.

## Compile on Ubuntu

Install the dependencies listed in the [GitHub Actions workflow](../../.github/workflows/opd2515-kernel.yml),
then run the compile check with a separate output directory.

```sh
bash tools/opd2515/build-ci.sh /path/to/opd2515-out
```

The script compiles the ARM64 kernel, in-tree modules, WCN7750 companion
modules, and firmware-independent speaker and splash helpers. It builds the
DTB from [verified-board.dts](verified-board.dts). The CI artifact contains
`Image`, `molokai-oppo-ivy.dtb`, `kernel.config`, `kernel-modules.tar.xz`
and `SHA256SUMS`. The module archive contains the stripped in-tree modules
and depmod indexes under `lib/modules/<release>`. The boot builder still
supplies device overrides and the embedded initramfs. Check the exact
kernel release before pairing any module tree with a boot image.
The earlier #191 [compile run](https://github.com/Axiang-dev/oppo-pad-mini-linux-kernel/actions/runs/52059499326)
predates module archiving and produced a release with a trailing plus.

The build stages WCN7750 and speaker sources from this Linux tree with
[stage-external.sh](stage-external.sh). It applies [the Armada series](armada-ath12k/README)
then [the OPD2515 Wi-Fi changes](wcn7750.patch) to a disposable copy. Build through the script to include those files.
For desktop builds #197 through #200, keep `CONFIG_OPD2515_ICC_BOOT_QUIRKS=y` and
leave `CONFIG_OPD2515_VISUAL_ENTRY` unset. Both [build-ci.sh](build-ci.sh)
and the [system build](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/port/opd2515-armada-alignment/armada/early-boot/build-locked-kernel.sh)
check these settings after olddefconfig. The interconnect workarounds run
independently of visual tracing.

## Package and boot ArmadaOS

The compile check leaves the embedded firmware and initramfs inputs empty.
To boot ArmadaOS, use the matching EFI payload, initramfs and root filesystem
from the system project. Follow its [early boot build guide](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/port/opd2515-armada-alignment/armada/early-boot/README.md)
when assembling a custom boot image. The EFI loader uses the memory layout
in the validated boot DTB. Verify that layout and boot-test any replacement.

The `NativeArmadaLocal` installer collects speaker calibration from the
target tablet's ColorOS. It stores those files in the tablet's Armada root
filesystem. At startup the speaker service verifies them and makes them
available to the audio driver before it opens the speaker graphs. The
calibration stays with the user's installation.

## Wireless candidate

Bluetooth adapts Armada patch 1166 from armada-os/armada at
`dfed5d61e344c473c6e3c654f4090d7f618f3a5a` to this tree without adding
WCN7860. Only OPD2515 selects the six supplies, per-board NVM and calibration,
and the tested shutdown sequence. Keep the tablet's own Bluetooth address.
Wi-Fi uses the Linux 7.4 patch series listed above. OPD2515 still uses five
rails, PAS calibration, PHY microcode via M3_INFO, and the stock trace file.
Test cold boot, simultaneous Bluetooth input and Wi-Fi traffic, toggling
each radio with the other active, and suspend/resume before changing the
system build lock. Keep each build with its own modules.

## Separate ARM64 EFI Stub experiment

The native entry still imports RAM and reservations into its built-in board
tree. An EFI Stub needs the boot manager's device tree, including the EFI
system table and memory map under /chosen. The optional profile keeps the
OPD2515 interconnect quirk and gives its modules a separate -efilab release.

Copy opd2515_defconfig to an empty output directory as .config. Run
`tools/opd2515/efi-stub-lab.sh prepare OUT/.config`, resolve olddefconfig,
then run `tools/opd2515/efi-stub-lab.sh check OUT/.config` and the normal
Armada config check. Start with an empty INITRAMFS_SOURCE. Assemble the
matching userspace and modules before building the final Image. Use the boot
manager's initrd directive for LoadFile2. CMDLINE_FORCE ignores initrd
paths supplied as load options. The lab configuration disables the runtime
mapping call, EFI runtime services and fixed-address ramoops writes until the
firmware memory map has been checked. Only use the
split board DTB in the boot manager. This config check does not test firmware
memory reservations, driver startup or the radio handoff on a tablet.
