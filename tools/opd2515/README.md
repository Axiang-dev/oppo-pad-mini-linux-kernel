# OPD2515 kernel

The [alignment plan](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/port/opd2515-armada-alignment/docs/opd2515-upstream-plan.zh-CN.md)
tracks work on `port/opd2515-armada-alignment` in both repositories.
The starting point is the **#188 test kernel** with its own module directory,
`7.4.0-rc1-opd2515-maint4`. The public [Preview 2 build lock](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/opd2515-rootfs-preview2/armada/opd2515-build.lock.json)
pins the earlier #184 source at `a47efd786`. The two module directories are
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
`Image`, `molokai-oppo-ivy.dtb`, `kernel.config` and `SHA256SUMS`.

The build stages WCN7750 and speaker sources from this Linux tree with
[stage-external.sh](stage-external.sh). The two patches beside it are applied
to a disposable source copy. Build through the script to include those files.
For the #188 desktop build, keep `CONFIG_OPD2515_ICC_BOOT_QUIRKS=y` and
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
