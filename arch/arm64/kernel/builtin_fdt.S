/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Built-in devicetree, see CONFIG_ARM64_BUILTIN_FDT. The slack after the blob
 * lets setup_machine_fdt() splice the bootloader's /memory in with
 * fdt_open_into(). In .data, not .init.data: it stays initial_boot_params,
 * which /sys/firmware/fdt and kexec_file read after init.
 */
#include <linux/linkage.h>

	.section .data, "aw", %progbits
	.align 3
	.globl __builtin_fdt
__builtin_fdt:
	/*
	 * CONFIG_ARM64_BUILTIN_FDT_NAME is a Kconfig string, so it already
	 * arrives quoted -- do not put it through __stringify(). The path is
	 * relative to arch/arm64/boot/dts, which the Makefile adds with -I.
	 */
	.incbin CONFIG_ARM64_BUILTIN_FDT_NAME
	.space 65536
	.align 3
	.globl __builtin_fdt_end
__builtin_fdt_end:
