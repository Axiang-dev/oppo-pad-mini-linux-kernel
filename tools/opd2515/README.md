# OPD2515 kernel

ArmadaOS Rootfs Preview 1 uses kernel `7.4.0-rc1-opd2515-diag68` (build #184).
The system build locks the source to [`970684e`](https://github.com/Axiang-dev/oppo-pad-mini-linux-kernel/tree/970684e50fa7b50a3f801163c8a18fb595e85c54).
The board changes are based on Linux commit
`6a876df4686788cd39128b62d7fcbff62f39278f`. The source tree preserves
the upstream Linux history and layout. Supplementary module sources live
in `drivers/staging/opd2515`.

[ArmadaOS download and installation](https://github.com/Axiang-dev/oppo-pad-mini-linux/releases/tag/opd2515-rootfs-preview1) · [Published build lock](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/opd2515-rootfs-preview1/armada/opd2515-build.lock.json) · [Kernel CI run](https://github.com/Axiang-dev/oppo-pad-mini-linux-kernel/actions/runs/49306986458)

## Compile on Ubuntu

Check out the pinned commit to reproduce the source used for the preview.
Install the dependencies listed in the [GitHub Actions workflow](../../.github/workflows/opd2515-kernel.yml),
then run the compile check with a separate output directory.

```sh
git switch --detach 970684e50fa7b50a3f801163c8a18fb595e85c54
bash tools/opd2515/build-ci.sh /path/to/opd2515-out
```

The script compiles the ARM64 kernel, in-tree modules, WCN7750 companion
modules, and firmware-independent speaker and splash helpers. It builds the
DTB from [verified-board.dts](verified-board.dts). The CI artifact contains
`Image`, `molokai-oppo-ivy.dtb`, `kernel.config` and `SHA256SUMS`.

## Package and boot ArmadaOS

The compile check leaves the embedded firmware and initramfs inputs empty.
To boot ArmadaOS, use the matching EFI payload, initramfs and root filesystem
from the system project. Follow its [early boot build guide](https://github.com/Axiang-dev/oppo-pad-mini-linux/blob/main/armada/early-boot/README.md)
when assembling a custom boot image. The EFI loader uses the memory layout
in the validated boot DTB. Verify that layout and boot-test any replacement.

The `NativeArmadaLocal` installer collects speaker calibration from the
target tablet's ColorOS. It stores those files in the tablet's Armada root
filesystem. At startup the speaker service verifies them and makes them
available to the audio driver before it opens the speaker graphs. The
calibration stays with the user's installation.
