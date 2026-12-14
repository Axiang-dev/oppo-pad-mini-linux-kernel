// SPDX-License-Identifier: GPL-2.0
/*
 * opd2515 splash framebuffer.
 *
 * The OPD2515 bootloader programs DPU/DSI/DSC for the XN254 panel and keeps
 * scanning out of the reserved splash region at 0xfc800000.  Mainline msm
 * reconfigures that path and the panel goes dark, so this driver simply
 * exposes the still-live bootloader framebuffer to fbcon.
 *
 * It reads the /chosen/framebuffer node directly instead of relying on
 * platform resources, because of_address_to_resource() hands back no memory
 * resource for a node under /chosen.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/fb.h>
#include <linux/vmalloc.h>

#define OPD_NAME "opd2515-splashfb"

static struct fb_info *opd_info;
static void __iomem *opd_vaddr;
static unsigned long opd_paddr;
static unsigned long opd_size;

static int opd_setcolreg(unsigned regno, unsigned red, unsigned green,
			 unsigned blue, unsigned transp, struct fb_info *info)
{
	u32 *palette = info->pseudo_palette;

	if (regno >= 16)
		return 1;

	/* fb_setcolreg() hands us 16 bit components; the panel is 8 bit. */
	red >>= 8;
	green >>= 8;
	blue >>= 8;
	transp >>= 8;
	palette[regno] = (transp << 24) | (red << 16) | (green << 8) | blue;
	return 0;
}

static const struct fb_ops opd_ops = {
	.owner		= THIS_MODULE,
	.fb_setcolreg	= opd_setcolreg,
	.fb_fillrect	= cfb_fillrect,
	.fb_copyarea	= cfb_copyarea,
	.fb_imageblit	= cfb_imageblit,
};

static int __init opd_init(void)
{
	struct device_node *np;
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	u32 reg[4];
	int ret;

	np = of_find_node_by_path("/chosen/framebuffer@fc800000");
	if (!np) {
		pr_err(OPD_NAME ": no /chosen/framebuffer node\n");
		return -ENODEV;
	}

	ret = of_property_read_u32_array(np, "reg", reg, 4);
	if (ret) {
		pr_err(OPD_NAME ": framebuffer node has no usable reg: %d\n", ret);
		return ret;
	}

	opd_paddr = ((u64)reg[0] << 32) | reg[1];
	opd_size = ((u64)reg[2] << 32) | reg[3];
	pr_info(OPD_NAME ": splash at %pa size 0x%lx\n", &opd_paddr, opd_size);

	opd_vaddr = ioremap_wc(opd_paddr, opd_size);
	if (!opd_vaddr)
		return -ENOMEM;

	opd_info = framebuffer_alloc(sizeof(u32) * 16, NULL);
	if (!opd_info) {
		iounmap(opd_vaddr);
		return -ENOMEM;
	}

	memset(&var, 0, sizeof(var));
	var.xres = 1680;
	var.yres = 2520;
	var.xres_virtual = var.xres;
	var.yres_virtual = var.yres;
	var.bits_per_pixel = 32;
	var.red.offset = 16;
	var.red.length = 8;
	var.green.offset = 8;
	var.green.length = 8;
	var.blue.offset = 0;
	var.blue.length = 8;
	var.transp.offset = 24;
	var.transp.length = 8;
	var.vmode = FB_VMODE_NONINTERLACED;

	memset(&fix, 0, sizeof(fix));
	strscpy(fix.id, OPD_NAME, sizeof(fix.id));
	fix.smem_start = opd_paddr;
	fix.smem_len = opd_size;
	fix.type = FB_TYPE_PACKED_PIXELS;
	fix.visual = FB_VISUAL_TRUECOLOR;
	fix.line_length = var.xres * 4;
	fix.accel = FB_ACCEL_NONE;

	opd_info->screen_base = (char __iomem *)opd_vaddr;
	opd_info->screen_size = opd_size;
	opd_info->fbops = &opd_ops;
	opd_info->var = var;
	opd_info->fix = fix;
	opd_info->pseudo_palette = opd_info->par;

	ret = register_framebuffer(opd_info);
	if (ret) {
		pr_err(OPD_NAME ": register_framebuffer failed: %d\n", ret);
		framebuffer_release(opd_info);
		iounmap(opd_vaddr);
		return ret;
	}

	pr_info(OPD_NAME ": registered fb%d %ux%u stride %u\n", opd_info->node,
		var.xres, var.yres, fix.line_length);
	return 0;
}

static void __exit opd_exit(void)
{
	unregister_framebuffer(opd_info);
	framebuffer_release(opd_info);
	iounmap(opd_vaddr);
}

module_init(opd_init);
module_exit(opd_exit);

MODULE_DESCRIPTION("OPD2515 bootloader splash framebuffer");
MODULE_LICENSE("GPL");
