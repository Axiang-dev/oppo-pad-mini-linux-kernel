# OPD2515 kernel

The OPPO Pad mini board changes are based on Linux commit
`6a876df4686788cd39128b62d7fcbff62f39278f` and the Armada OS #184 device test.
The source tree retains the upstream Linux layout and history. Device changes
are in the corresponding kernel directories. The supplementary module sources
used during packaging are in `drivers/staging/opd2515`.

## Compile on Ubuntu

Install the dependencies listed in `.github/workflows/opd2515-kernel.yml`,
then run the same build as GitHub Actions.

```sh
bash tools/opd2515/build-ci.sh /path/to/opd2515-out
```

The workflow compiles an ARM64 Image, the OPD2515 DTB and the in-tree modules.
It also builds the WCN7750 companion modules and the firmware-independent
speaker and splash helpers. The generated Image is intended for compilation
checks. Booting Armada OS requires the matching EFI payload, initramfs,
locally supplied firmware and root filesystem. The audio APM and AMDB modules
use device-specific graph data in the bootable build. Those graph inputs and
their redistribution rights are tracked with the Armada OS packaging work.

The DTS in this directory records the runtime overlay stack used for #184.
The EFI loader uses a fixed layout in the validated binary DTB. Building a
fresh EFI candidate requires verifying that layout and testing the result on
the tablet.
