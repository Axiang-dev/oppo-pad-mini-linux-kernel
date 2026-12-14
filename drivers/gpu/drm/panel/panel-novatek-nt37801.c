// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2024 Linaro Limited

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/module.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

#include <video/mipi_display.h>

#include "panel-novatek-nt37801-sequences.h"
#include "panel-novatek-nt37801-xn254-init.h"

struct novatek_nt37801 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	unsigned int refresh;
	struct drm_dsc_config dsc;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *vddr_en_gpio;		/* OPPO XN254 */
	struct gpio_desc *panel_en_gpio;	/* OPPO XN254 */
	struct regulator_bulk_data *supplies;
	const struct nt37801_panel_desc *desc;
};

/*
 * One entry per panel model. Everything that differs between the panels this
 * driver supports lives here, so adding a board does not fork the code.
 */
struct nt37801_panel_desc {
	const char *name;
	const struct drm_display_mode *mode;
	const struct regulator_bulk_data *supplies;
	unsigned int num_supplies;
	unsigned int lanes;
	unsigned int format;
	unsigned long mode_flags;
	/* DSC */
	u8 dsc_version_minor;
	u16 slice_width;
	u16 slice_height;
	u8 slice_count;
	u8 bits_per_component;
	/* hardware quirks */
	bool has_vddr_en;
	bool has_panel_en;
	u16 default_brightness;
	u16 max_brightness;
	/* bring-up sequence: either the built-in function or a raw FDT stream */
	void (*on)(struct novatek_nt37801 *ctx,
		   struct mipi_dsi_multi_context *dsi_ctx);
	const u8 *on_seq;
	size_t on_seq_len;
	const u8 *off_seq;
	size_t off_seq_len;
};

static const struct regulator_bulk_data novatek_nt37801_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vci" },
	{ .supply = "vdd" },
};

/*
 * OPPO XN254: the rail order is part of the panel's power-up contract
 * (vddio -> vdd -> vci), and the panel needs two extra enable lines.
 */
static const struct regulator_bulk_data oppo_xn254_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
	{ .supply = "vci" },
};

static inline struct novatek_nt37801 *to_novatek_nt37801(struct drm_panel *panel)
{
	return container_of(panel, struct novatek_nt37801, panel);
}

static void novatek_nt37801_reset(struct novatek_nt37801 *ctx)
{
	/*
	 * Vendor reset sequence for this panel:
	 *     qcom,mdss-dsi-reset-sequence = <1 2>, <0 5>, <1 25>;
	 * i.e. physical HIGH 2 ms, physical LOW 5 ms, physical HIGH 25 ms.
	 * reset_gpio is GPIO_ACTIVE_LOW, so logical 0 drives the line high.
	 *
	 * The generic upstream timings (10-21 ms per phase) are too coarse for
	 * this panel: it does come up far enough to scan out, but never starts
	 * emitting TE, which leaves the DPU waiting on every vblank.
	 */
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);	/* line HIGH */
	usleep_range(2000, 2500);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);	/* line LOW  */
	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);	/* line HIGH */
	usleep_range(25000, 26000);
}

#define NT37801_DCS_SWITCH_PAGE			0xf0

#define novatek_nt37801_switch_page(dsi_ctx, page) \
	mipi_dsi_dcs_write_seq_multi((dsi_ctx), NT37801_DCS_SWITCH_PAGE, \
				     0x55, 0xaa, 0x52, 0x08, (page))

static void novatek_nt37801_on(struct mipi_dsi_multi_context *dsi_ctx)
{
	dsi_ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	novatek_nt37801_switch_page(dsi_ctx, 0x01);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x01);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xc5, 0x0b, 0x0b, 0x0b);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xff, 0xaa, 0x55, 0xa5, 0x80);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x02);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xf5, 0x10);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x1b);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xf4, 0x55);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x18);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xf8, 0x19);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x0f);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xfc, 0x00);
	mipi_dsi_dcs_set_column_address_multi(dsi_ctx, 0x0000, 0x059f);
	mipi_dsi_dcs_set_page_address_multi(dsi_ctx, 0x0000, 0x0c7f);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x90, 0x03, 0x03);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x91,
				     0x89, 0x28, 0x00, 0x28, 0xc2, 0x00, 0x02,
				     0x68, 0x04, 0x6c, 0x00, 0x0a, 0x02, 0x77,
				     0x01, 0xe9, 0x10, 0xf0);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xff, 0xaa, 0x55, 0xa5, 0x81);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x23);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xfb,
				     0x00, 0x01, 0x00, 0x11, 0x33, 0x33, 0x33,
				     0x55, 0x57, 0xd0, 0x00, 0x00, 0x44, 0x56,
				     0x77, 0x78, 0x9a, 0xbc, 0xdd, 0xf0);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x06);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xf3, 0xdc);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, MIPI_DCS_SET_GAMMA_CURVE, 0x00);
	mipi_dsi_dcs_set_tear_on_multi(dsi_ctx, MIPI_DSI_DCS_TEAR_MODE_VBLANK);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x3b, 0x00, 0x18, 0x00, 0x10);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, MIPI_DCS_WRITE_CONTROL_DISPLAY,
				     0x20);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x51,
				     0x07, 0xff, 0x07, 0xff, 0x0f, 0xff);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x5a, 0x01);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x5f, 0x00);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x9c, 0x01);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, MIPI_DCS_WRITE_MEMORY_START);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x2f, 0x00);

	novatek_nt37801_switch_page(dsi_ctx, 0x01);
	mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0xb2, 0x55, 0x01, 0xff, 0x03);
	mipi_dsi_dcs_exit_sleep_mode_multi(dsi_ctx);
	mipi_dsi_msleep(dsi_ctx, 120);
	mipi_dsi_dcs_set_display_on_multi(dsi_ctx);
	mipi_dsi_msleep(dsi_ctx, 20);
}

/*
 * OPPO XN254 bring-up: replay the FDT stream, then enable TE reporting.
 *
 * The FDT on-command only carries the panel's private register writes; the
 * tear-on command is driver responsibility (downstream does it through
 * qcom,mdss-dsi-te-dcs-command). Without it the panel never pulses TE, the
 * DPU waits forever for a vsync, and the screen stays black after the first
 * frame. Keep this call even if the FDT stream looks complete.
 */
static void oppo_xn254_on(struct novatek_nt37801 *ctx,
			  struct mipi_dsi_multi_context *dsi_ctx)
{
	int i;

	dsi_ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	/*
	 * Replay the vendor panel sequence one DCS command at a time.
	 *
	 * The table is the verbatim qcom,mdss-dsi-on-command of the vendor panel
	 * definition for this exact panel (dsi-panel-XN254-P-D-A0040-dsc-cmd.dtsi):
	 * 238 commands / 2793 bytes, including SET_COLUMN_ADDRESS (0x2A),
	 * SET_PAGE_ADDRESS (0x2B), SET_TEAR_ON (0x35) and the 120 Hz timing
	 * switch (0x2F 01).
	 *
	 * mipi_dsi_dcs_write_buffer() chooses the short or long packet format
	 * from the payload length, so the original packet types are preserved.
	 */
	for (i = 0; i < XN254_INIT_CMDS_COUNT; i++) {
		const struct xn254_init_cmd *cmd = &xn254_init_cmds[i];

		mipi_dsi_dcs_write_buffer_multi(dsi_ctx, cmd->payload, cmd->len);
		if (dsi_ctx->accum_err)
			return;
	}

	/*
	 * The vendor table leaves TE configured with private parameters
	 * (SET_TEAR_ON 0xE3 at index 119), which is not a VBLANK tear source.
	 * Re-issue a plain SET_TEAR_ON(0) so the panel emits TE every vblank,
	 * matching qcom,mdss-dsi-te-pin-select = <1> on the DPU side.
	 */
	mipi_dsi_dcs_set_tear_on_multi(dsi_ctx, MIPI_DSI_DCS_TEAR_MODE_VBLANK);
	if (dsi_ctx->accum_err)
		return;
}

#define oppo_xn254_switch_page(dsi_ctx, page) \
	mipi_dsi_dcs_write_seq_multi((dsi_ctx), NT37801_DCS_SWITCH_PAGE, \
				     0x55, 0xaa, 0x52, 0x08, (page))

static int novatek_nt37801_off(struct novatek_nt37801 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };

	dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 20);

	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 120);

	return dsi_ctx.accum_err;
}

/* Per-mode DCS values from the XN254 ColorOS timing command sets. */
static const struct {
	unsigned int hz;
	u8 rate;
	u8 compensation;
} xn254_refresh_modes[] = {
	{ 120, 0x01, 0x4b },
	{  60, 0x03, 0x5f },
	{  90, 0x02, 0x40 },
	{ 144, 0x00, 0x4b },
};

static void oppo_xn254_set_refresh(struct mipi_dsi_multi_context *dsi_ctx,
				  unsigned int refresh)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(xn254_refresh_modes); i++) {
		if (xn254_refresh_modes[i].hz != refresh)
			continue;

		mipi_dsi_dcs_write_buffer_multi(dsi_ctx,
			(u8[]){ 0x2f, xn254_refresh_modes[i].rate }, 2);
		oppo_xn254_switch_page(dsi_ctx, 0);
		mipi_dsi_dcs_write_seq_multi(dsi_ctx, 0x6f, 0x41);
		mipi_dsi_dcs_write_buffer_multi(dsi_ctx,
			(u8[]){ 0xbe, xn254_refresh_modes[i].compensation }, 2);
		return;
	}

	dsi_ctx->accum_err = -EINVAL;
}

/*
 * OPPO XN254 needs a staged power-up (vddio -> vdd -> vddr_en -> vci ->
 * panel_en -> reset) before the DSI stream is replayed. The delays are part
 * of the panel's power sequencing contract.
 */
static int oppo_xn254_prepare(struct drm_panel *panel)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };
	struct drm_dsc_picture_parameter_set pps;
	int ret;

	ret = regulator_enable(ctx->supplies[0].consumer);	/* vddio */
	if (ret < 0)
		return ret;
	msleep(2);

	ret = regulator_enable(ctx->supplies[1].consumer);	/* vdd */
	if (ret < 0)
		goto err_vddio;
	msleep(15);

	gpiod_set_value_cansleep(ctx->vddr_en_gpio, 1);
	msleep(3);

	ret = regulator_enable(ctx->supplies[2].consumer);	/* vci */
	if (ret < 0)
		goto err_vddr;
	msleep(15);

	gpiod_set_value_cansleep(ctx->panel_en_gpio, 1);
	msleep(3);

	novatek_nt37801_reset(ctx);

	/* qcom,mdss-dsi-init-delay-us = <1000> in the vendor panel DT */
	usleep_range(1000, 1500);

	ctx->desc->on(ctx, &dsi_ctx);
	/* The stock initialization already selects 120 Hz. */
	if (!dsi_ctx.accum_err && ctx->refresh && ctx->refresh != 120)
		oppo_xn254_set_refresh(&dsi_ctx, ctx->refresh);

	drm_dsc_pps_payload_pack(&pps, &ctx->dsc);
	mipi_dsi_picture_parameter_set_multi(&dsi_ctx, &pps);
	if (dsi_ctx.accum_err) {
		ret = dsi_ctx.accum_err;
		goto err;
	}

	msleep(28);
	return 0;

err:
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	gpiod_set_value_cansleep(ctx->panel_en_gpio, 0);
	regulator_disable(ctx->supplies[2].consumer);
err_vddr:
	gpiod_set_value_cansleep(ctx->vddr_en_gpio, 0);
	regulator_disable(ctx->supplies[1].consumer);
err_vddio:
	regulator_disable(ctx->supplies[0].consumer);
	return ret;
}

static int oppo_xn254_unprepare(struct drm_panel *panel)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	if (ctx->desc->off_seq)
		mipi_dsi_dcs_write_buffer_multi(&dsi_ctx, ctx->desc->off_seq,
						ctx->desc->off_seq_len);
	msleep(120);

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	gpiod_set_value_cansleep(ctx->panel_en_gpio, 0);
	msleep(3);
	regulator_disable(ctx->supplies[2].consumer);
	gpiod_set_value_cansleep(ctx->vddr_en_gpio, 0);
	msleep(3);
	regulator_disable(ctx->supplies[1].consumer);
	regulator_disable(ctx->supplies[0].consumer);

	return 0;
}

static int novatek_nt37801_prepare(struct drm_panel *panel)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };
	struct drm_dsc_picture_parameter_set pps;
	int ret;

	if (ctx->desc->has_panel_en)
		return oppo_xn254_prepare(panel);

	ret = regulator_bulk_enable(ctx->desc->num_supplies, ctx->supplies);
	if (ret < 0)
		return ret;

	novatek_nt37801_reset(ctx);
	novatek_nt37801_on(&dsi_ctx);
	drm_dsc_pps_payload_pack(&pps, &ctx->dsc);
	mipi_dsi_picture_parameter_set_multi(&dsi_ctx, &pps);
	mipi_dsi_compression_mode_multi(&dsi_ctx, true);
	if (dsi_ctx.accum_err) {
		ret = dsi_ctx.accum_err;
		goto err;
	}

	msleep(28);

	return 0;

err:
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	regulator_bulk_disable(ARRAY_SIZE(novatek_nt37801_supplies),
			       ctx->supplies);

	return ret;
}

static int novatek_nt37801_unprepare(struct drm_panel *panel)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);
	struct device *dev = &ctx->dsi->dev;

	if (ctx->desc->has_panel_en)
		return oppo_xn254_unprepare(panel);
	int ret;

	ret = novatek_nt37801_off(ctx);
	if (ret < 0)
		dev_err(dev, "Failed to un-initialize panel: %d\n", ret);

	gpiod_set_value_cansleep(ctx->reset_gpio, 1);

	regulator_bulk_disable(ARRAY_SIZE(novatek_nt37801_supplies),
			       ctx->supplies);

	return 0;
}

static const struct drm_display_mode novatek_nt37801_mode = {
	.clock = (1440 + 20 + 4 + 20) * (3200 + 20 + 2 + 18) * 120 / 1000,
	.hdisplay = 1440,
	.hsync_start = 1440 + 20,
	.hsync_end = 1440 + 20 + 4,
	.htotal = 1440 + 20 + 4 + 20,
	.vdisplay = 3200,
	.vsync_start = 3200 + 20,
	.vsync_end = 3200 + 20 + 2,
	.vtotal = 3200 + 20 + 2 + 18,
	.type = DRM_MODE_TYPE_DRIVER,
};

/*
 * OPPO Pad Mini XN254_P_D_A0040: 1680x2520 command-mode AMOLED.
 * Porches come from the panel's runtime FDT.
 */
static const struct drm_display_mode oppo_xn254_mode = {
	.clock = (1680 + 64 + 32 + 48) * (2520 + 136 + 8 + 24) * 120 / 1000,
	.hdisplay = 1680,
	.hsync_start = 1680 + 64,
	.hsync_end = 1680 + 64 + 32,
	.htotal = 1680 + 64 + 32 + 48,
	.vdisplay = 2520,
	.vsync_start = 2520 + 136,
	.vsync_end = 2520 + 136 + 8,
	.vtotal = 2520 + 136 + 8 + 24,
	.width_mm = 124,
	.height_mm = 186,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int novatek_nt37801_get_modes(struct drm_panel *panel,
				     struct drm_connector *connector)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);

	unsigned int i;

	if (ctx->desc->mode != &oppo_xn254_mode)
		return drm_connector_helper_get_modes_fixed(connector, ctx->desc->mode);

	for (i = 0; i < ARRAY_SIZE(xn254_refresh_modes); i++) {
		struct drm_display_mode *mode;

		mode = drm_mode_duplicate(connector->dev, &oppo_xn254_mode);
		if (!mode)
			break;

		if (xn254_refresh_modes[i].hz != 120)
			mode->type &= ~DRM_MODE_TYPE_PREFERRED;
		mode->clock = mode->htotal * mode->vtotal *
			xn254_refresh_modes[i].hz / 1000;
		drm_mode_set_name(mode);
		drm_mode_probed_add(connector, mode);
	}

	connector->display_info.width_mm = oppo_xn254_mode.width_mm;
	connector->display_info.height_mm = oppo_xn254_mode.height_mm;

	return i;
}

static void novatek_nt37801_mode_set(struct drm_panel *panel,
				     const struct drm_display_mode *mode)
{
	struct novatek_nt37801 *ctx = to_novatek_nt37801(panel);

	if (ctx->desc->mode == &oppo_xn254_mode)
		ctx->refresh = drm_mode_vrefresh(mode);
}

static const struct drm_panel_funcs novatek_nt37801_panel_funcs = {
	.mode_set = novatek_nt37801_mode_set,
	.prepare = novatek_nt37801_prepare,
	.unprepare = novatek_nt37801_unprepare,
	.get_modes = novatek_nt37801_get_modes,
};

static int novatek_nt37801_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness = backlight_get_brightness(bl);
	int ret;

	dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	ret = mipi_dsi_dcs_set_display_brightness_large(dsi, brightness);
	if (ret < 0)
		return ret;

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	return 0;
}

static const struct backlight_ops novatek_nt37801_bl_ops = {
	.update_status = novatek_nt37801_bl_update_status,
};

static struct backlight_device *
novatek_nt37801_create_backlight(struct mipi_dsi_device *dsi,
				 const struct nt37801_panel_desc *desc)
{
	struct device *dev = &dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = desc->default_brightness,
		.max_brightness = desc->max_brightness,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					      &novatek_nt37801_bl_ops, &props);
}

static int novatek_nt37801_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct novatek_nt37801 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct novatek_nt37801, panel,
				   &novatek_nt37801_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->desc = device_get_match_data(dev);
	if (!ctx->desc)
		return dev_err_probe(dev, -ENODEV, "No panel description\n");

	ret = devm_regulator_bulk_get_const(dev, ctx->desc->num_supplies,
					    ctx->desc->supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	if (ctx->desc->has_vddr_en) {
		ctx->vddr_en_gpio = devm_gpiod_get(dev, "vddr-en", GPIOD_OUT_LOW);
		if (IS_ERR(ctx->vddr_en_gpio))
			return dev_err_probe(dev, PTR_ERR(ctx->vddr_en_gpio),
					     "Failed to get vddr-en-gpios\n");
	}

	if (ctx->desc->has_panel_en) {
		ctx->panel_en_gpio = devm_gpiod_get(dev, "panel-en", GPIOD_OUT_LOW);
		if (IS_ERR(ctx->panel_en_gpio))
			return dev_err_probe(dev, PTR_ERR(ctx->panel_en_gpio),
					     "Failed to get panel-en-gpios\n");
	}

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = ctx->desc->lanes;
	dsi->format = ctx->desc->format;
	dsi->mode_flags = ctx->desc->mode_flags;

	ctx->panel.prepare_prev_first = true;
	ctx->panel.backlight = novatek_nt37801_create_backlight(dsi, ctx->desc);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	/* This panel only supports DSC; unconditionally enable it */
	dsi->dsc = &ctx->dsc;
	ctx->dsc.dsc_version_major = 1;
	ctx->dsc.dsc_version_minor = ctx->desc->dsc_version_minor;
	ctx->dsc.slice_height = ctx->desc->slice_height;
	ctx->dsc.slice_width = ctx->desc->slice_width;
	ctx->dsc.slice_count = ctx->desc->slice_count;
	ctx->dsc.bits_per_component = ctx->desc->bits_per_component;
	ctx->dsc.bits_per_pixel = 8 << 4; /* 4 fractional bits */
	ctx->dsc.block_pred_enable = true;

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static void novatek_nt37801_remove(struct mipi_dsi_device *dsi)
{
	struct novatek_nt37801 *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);
}

static const struct nt37801_panel_desc novatek_nt37801_desc = {
	.name = "NT37801",
	.mode = &novatek_nt37801_mode,
	.supplies = novatek_nt37801_supplies,
	.num_supplies = ARRAY_SIZE(novatek_nt37801_supplies),
	.lanes = 4,
	.format = MIPI_DSI_FMT_RGB888,
	.mode_flags = MIPI_DSI_MODE_NO_EOT_PACKET | MIPI_DSI_CLOCK_NON_CONTINUOUS,
	.dsc_version_minor = 1,
	.slice_width = 720,
	.slice_height = 40,
	.slice_count = 2,
	.bits_per_component = 8,
	.has_vddr_en = false,
	.has_panel_en = false,
	.default_brightness = 4095,
	.max_brightness = 4095,
	.on = NULL,			/* uses the built-in bring-up below */
	.on_seq = NULL,
	.on_seq_len = 0,
	.off_seq = NULL,
	.off_seq_len = 0,
};

static const struct nt37801_panel_desc oppo_xn254_desc = {
	.name = "OPPO XN254_P_D_A0040",
	.mode = &oppo_xn254_mode,
	.supplies = oppo_xn254_supplies,
	.num_supplies = ARRAY_SIZE(oppo_xn254_supplies),
	.lanes = 4,
	.format = MIPI_DSI_FMT_RGB101010,
	.mode_flags = MIPI_DSI_MODE_NO_EOT_PACKET |
		      MIPI_DSI_CLOCK_NON_CONTINUOUS |
		      MIPI_DSI_MODE_LPM |
		      MIPI_DSI_MODE_DSC_ALL_SLICES_IN_PKT,
	.dsc_version_minor = 2,
	.slice_width = 840,
	.slice_height = 24,
	.slice_count = 2,
	.bits_per_component = 10,
	.has_vddr_en = true,
	.has_panel_en = true,
	.default_brightness = 1638,
	.max_brightness = 4094,
	.on = oppo_xn254_on,
	.on_seq = xn254_on_sequence,
	.on_seq_len = ARRAY_SIZE(xn254_on_sequence),
	.off_seq = xn254_off_sequence,
	.off_seq_len = ARRAY_SIZE(xn254_off_sequence),
};

static const struct of_device_id novatek_nt37801_of_match[] = {
	{ .compatible = "novatek,nt37801", .data = &novatek_nt37801_desc },
	{ .compatible = "oppo,xn254-p-d-a0040", .data = &oppo_xn254_desc },
	{}
};
MODULE_DEVICE_TABLE(of, novatek_nt37801_of_match);

static struct mipi_dsi_driver novatek_nt37801_driver = {
	.probe = novatek_nt37801_probe,
	.remove = novatek_nt37801_remove,
	.driver = {
		.name = "panel-novatek-nt37801",
		.of_match_table = novatek_nt37801_of_match,
	},
};
module_mipi_dsi_driver(novatek_nt37801_driver);

MODULE_AUTHOR("Krzysztof Kozlowski <krzysztof.kozlowski@linaro.org>");
MODULE_DESCRIPTION("Panel driver for the Novatek NT37801/NT37810 AMOLED DSI panel");
MODULE_LICENSE("GPL");
