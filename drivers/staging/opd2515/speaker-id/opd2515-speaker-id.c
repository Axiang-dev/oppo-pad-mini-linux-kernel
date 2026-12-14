// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>

#define TFA986X_REVISION_REG	0x03
#define TFA986X_REVISION		0x66
#define TFA986X_SYS_CTRL0	0x00
#define TFA986X_PWDN		BIT(0)
#define TFA986X_AMPE		BIT(3)
#define TFA986X_DCA		BIT(4)
#define TFA986X_TDM_FORMAT	0x20
#define TFA986X_TDM_FORMAT_MASK	GENMASK(15, 6)
#define TFA986X_STOCK_FORMAT	0x2f00
#define TFA986X_TDM_SLOTS	0x21
#define TFA986X_INPUT_SLOT_MASK	GENMASK(11, 8)

static unsigned int address = 0x35;
module_param(address, uint, 0444);
MODULE_PARM_DESC(address, "Amplifier address to probe (0x34 or 0x35)");

static bool pair;
module_param(pair, bool, 0444);
MODULE_PARM_DESC(pair, "Keep both amplifiers powered and out of reset during reads");

static bool standby_slots;
module_param(standby_slots, bool, 0444);
MODULE_PARM_DESC(standby_slots, "Verify stock PCM slots with speaker output powered down");

static int opd2515_read_register(struct i2c_client *client, unsigned short addr,
				 u8 reg, u16 *value)
{
	u8 data[2];
	struct i2c_msg messages[] = {
		{ .addr = addr, .len = sizeof(reg), .buf = &reg },
		{ .addr = addr, .flags = I2C_M_RD, .len = sizeof(data), .buf = data },
	};
	int ret;

	ret = i2c_transfer(client->adapter, messages, ARRAY_SIZE(messages));
	if (ret != ARRAY_SIZE(messages))
		return ret < 0 ? ret : -EIO;

	*value = get_unaligned_be16(data);
	return 0;
}

static int opd2515_read_revision(struct i2c_client *client, unsigned short addr,
				 int attempt)
{
	u16 revision;
	int ret;

	ret = opd2515_read_register(client, addr, TFA986X_REVISION_REG, &revision);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "speaker ID read %d at %#x failed\n", attempt, addr);

	dev_info(&client->dev, "speaker ID read %d at %#x: %#04x\n",
		 attempt, addr, revision);
	return (revision & 0xff) == TFA986X_REVISION ? 0 : -ENODEV;
}

static int opd2515_check_standby(struct i2c_client *client, unsigned short addr)
{
	u16 control;
	int ret;

	ret = opd2515_read_register(client, addr, TFA986X_SYS_CTRL0, &control);
	if (ret)
		return ret;

	dev_info(&client->dev, "standby at %#x: SYS_CTRL0=%#06x\n", addr, control);
	if ((control & (TFA986X_PWDN | TFA986X_AMPE | TFA986X_DCA)) != TFA986X_PWDN)
		return -EBUSY;

	return 0;
}

static int opd2515_update_register(struct i2c_client *client, unsigned short addr,
				   u8 reg, u16 mask, u16 value)
{
	u8 data[] = { reg, 0, 0 };
	struct i2c_msg message = { .addr = addr, .len = sizeof(data), .buf = data };
	u16 before, after;
	int ret;

	ret = opd2515_read_register(client, addr, reg, &before);
	if (ret)
		return ret;

	put_unaligned_be16((before & ~mask) | (value & mask), data + 1);
	ret = i2c_transfer(client->adapter, &message, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;

	ret = opd2515_read_register(client, addr, reg, &after);
	if (ret)
		return ret;

	dev_info(&client->dev, "standby at %#x: reg %#04x %#06x -> %#06x\n",
		 addr, reg, before, after);
	return (after & mask) == (value & mask) ? 0 : -EIO;
}

static int opd2515_check_slots(struct i2c_client *client, unsigned short addr)
{
	int ret;

	ret = opd2515_check_standby(client, addr);
	if (ret)
		return ret;
	ret = opd2515_update_register(client, addr, TFA986X_TDM_FORMAT,
				      TFA986X_TDM_FORMAT_MASK, TFA986X_STOCK_FORMAT);
	if (ret)
		return ret;
	ret = opd2515_update_register(client, addr, TFA986X_TDM_SLOTS,
				      TFA986X_INPUT_SLOT_MASK, addr == 0x34 ? 0 : BIT(8));
	if (ret)
		return ret;

	return opd2515_check_standby(client, addr);
}

static struct gpio_desc *opd2515_peer_reset(struct i2c_client *client,
					  unsigned short peer_addr)
{
	struct device *dev = &client->dev;
	struct gpio_desc *reset = ERR_PTR(-ENODEV);
	struct i2c_client *peer;
	struct device_node *node;
	struct device_node *parent;
	u32 reg;

	parent = of_get_parent(dev->of_node);
	if (!parent)
		return reset;

	for_each_available_child_of_node(parent, node) {
		if (!of_device_is_compatible(node, "opd2515,tfa986x-identify") ||
		    of_property_read_u32(node, "reg", &reg) || reg != peer_addr)
			continue;

		peer = of_find_i2c_device_by_node(node);
		if (peer) {
			if (peer->adapter == client->adapter && peer->addr == peer_addr)
				reset = devm_fwnode_gpiod_get_index(dev, of_fwnode_handle(node),
						"reset", 0, GPIOD_OUT_HIGH, "opd2515-peer-reset");
			put_device(&peer->dev);
		}
		of_node_put(node);
		break;
	}
	of_node_put(parent);
	return reset;
}

static int opd2515_speaker_id(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	unsigned short peer_addr = address == 0x34 ? 0x35 : 0x34;
	struct regulator *supply;
	struct gpio_desc *reset;
	struct gpio_desc *peer_reset = NULL;
	int attempt, ret, disable;

	if ((address != 0x34 && address != 0x35) || client->addr != address)
		return -ENODEV;

	if (standby_slots && !pair)
		return -EINVAL;

	supply = devm_regulator_get(dev, "vdd");
	if (IS_ERR(supply))
		return dev_err_probe(dev, PTR_ERR(supply), "get amplifier supply\n");
	reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(reset))
		return dev_err_probe(dev, PTR_ERR(reset), "get amplifier reset\n");
	if (pair) {
		peer_reset = opd2515_peer_reset(client, peer_addr);
		if (IS_ERR(peer_reset))
			return dev_err_probe(dev, PTR_ERR(peer_reset), "get peer amplifier reset\n");
	}

	ret = regulator_enable(supply);
	if (ret)
		return dev_err_probe(dev, ret, "enable amplifier supply\n");

	usleep_range(5000, 6000);
	gpiod_set_value_cansleep(reset, 0);
	if (peer_reset)
		gpiod_set_value_cansleep(peer_reset, 0);
	usleep_range(5000, 6000);
	for (attempt = 1; attempt <= 2; attempt++) {
		ret = opd2515_read_revision(client, address, attempt);
		if (ret)
			break;
		if (peer_reset) {
			ret = opd2515_read_revision(client, peer_addr, attempt);
			if (ret)
				break;
		}
	}
	if (!ret && standby_slots) {
		ret = opd2515_check_slots(client, address);
		if (!ret)
			ret = opd2515_check_slots(client, peer_addr);
		if (ret)
			dev_err_probe(dev, ret, "standby speaker slot check\n");
	}
	if (peer_reset)
		gpiod_set_value_cansleep(peer_reset, 1);
	gpiod_set_value_cansleep(reset, 1);
	disable = regulator_disable(supply);
	if (disable)
		dev_err(dev, "could not release amplifier supply vote: %d\n", disable);

	return ret ?: disable;
}

static const struct of_device_id opd2515_speaker_of_match[] = {
	{ .compatible = "opd2515,tfa986x-identify" },
	{}
};
MODULE_DEVICE_TABLE(of, opd2515_speaker_of_match);

static struct i2c_driver opd2515_speaker_driver = {
	.driver = {
		.name = "opd2515-speaker-id",
		.of_match_table = opd2515_speaker_of_match,
	},
	.probe = opd2515_speaker_id,
};
module_i2c_driver(opd2515_speaker_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OPD2515 amplifier identification and powered-down slot check");

