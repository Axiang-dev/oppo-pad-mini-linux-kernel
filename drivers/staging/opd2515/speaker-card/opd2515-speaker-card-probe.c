// SPDX-License-Identifier: GPL-2.0-only
#include <dt-bindings/sound/qcom,q6dsp-lpass-ports.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/machine.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/workqueue.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#define SPEAKER_RATE 48000
#define SPEAKER_CHANNELS 2
#define SPEAKER_SLOT_WIDTH 32
#define CARD_PROBE_NAME "opd2515-speaker-card-probe"
#define TLMM_NAME "f100000.pinctrl"
#define MI2S_PLAYBACK "speaker-mi2s-playback"
#define MI2S_IDLE "speaker-mi2s-idle"
#define TFA_CTRL 0x00
#define TFA_CTRL1 0x01
#define TFA_MANSCONF BIT(2)
#define TFA_PWDN BIT(0)
#define TFA_AMPE BIT(3)
#define TFA_OUTPUT_ENABLE (TFA_AMPE | BIT(4))
#define TFA_ALARMS 0x10
#define TFA_VOLTAGE_TEMP_OK GENMASK(3, 1)
#define TFA_OUTPUT_FAULTS (BIT(4) | BIT(15))
#define TFA_RX_STATUS 0x11
#define TFA_CLOCK_LOCK (BIT(0) | BIT(7))
#define TFA_INTERFACE_ERROR (BIT(2) | BIT(8))
#define TFA_OUTPUT_STATUS (BIT(9) | BIT(10))
#define TFA_CLIPPING BIT(12)

struct opd2515_card_probe {
	struct snd_soc_card card;
	struct snd_soc_dai_link links[2];
	struct snd_soc_dai_link_component cpu[2];
	struct snd_soc_dai_link_component platform;
	struct clk *bclk;
	struct gpio_desc *resets[2];
	struct regmap *tfa[2];
	struct regulator *amp_supply;
	struct delayed_work amp_clock_work;
	bool playback_running;
	bool capture_running;
	struct pinctrl *pins;
	struct pinctrl_state *active;
	struct pinctrl_state *idle;
	unsigned long original_rate;
};

static struct platform_device *card_device;
static bool direct_graph;
module_param(direct_graph, bool, 0400);
static bool auto_feedback_audition;
module_param(auto_feedback_audition, bool, 0400);
MODULE_PARM_DESC(auto_feedback_audition, "Run a bounded stereo audition while playback and feedback are active");

static bool route_pins;
module_param(route_pins, bool, 0444);
MODULE_PARM_DESC(route_pins, "Mux MI2S pins during the silent PCM test");

static bool verify_amps;
module_param(verify_amps, bool, 0444);
MODULE_PARM_DESC(verify_amps, "Verify amplifier clock reception with output stages disabled");

static bool receiver_configured;
module_param(receiver_configured, bool, 0444);
MODULE_PARM_DESC(receiver_configured, "Set the receiver's I2C configuration-complete bit");

static bool pulse_output;
module_param(pulse_output, bool, 0600);
MODULE_PARM_DESC(pulse_output, "Enable the selected Class-D output once for a bounded quiet test");

static unsigned int output_slot;
module_param(output_slot, uint, 0400);
MODULE_PARM_DESC(output_slot, "Speaker slot selected for a quiet audition (2 selects both)");

static bool stock_idle_power;
module_param(stock_idle_power, bool, 0400);
MODULE_PARM_DESC(stock_idle_power, "Apply the stock speaker profile's idle power field");

static unsigned int audition_seconds;
module_param(audition_seconds, uint, 0400);
MODULE_PARM_DESC(audition_seconds, "Optional one-shot desktop audition window, capped at 60 seconds");

static bool continuous_feedback;
module_param(continuous_feedback, bool, 0400);
MODULE_PARM_DESC(continuous_feedback, "Keep stereo output active while protected playback and feedback run");

static bool sample_activity;
module_param(sample_activity, bool, 0400);
MODULE_PARM_DESC(sample_activity, "Log power-mode status during alternating silence and tone");

static bool stock_tdm_input;
module_param(stock_tdm_input, bool, 0400);
MODULE_PARM_DESC(stock_tdm_input, "Use the stock second TDM input slot mapping");

static bool playback_sd1;
module_param(playback_sd1, bool, 0400);
MODULE_PARM_DESC(playback_sd1, "Use GPIO124 for the SD1 playback comparison");

static bool feedback_capture;
module_param(feedback_capture, bool, 0400);
MODULE_PARM_DESC(feedback_capture, "Add the secondary MI2S receive-only feedback link");

static bool feedback_probe;
module_param(feedback_probe, bool, 0400);
MODULE_PARM_DESC(feedback_probe, "Test one amplifier's stock V/I return with a bounded pulse");

static bool feedback_swap_senses;
module_param(feedback_swap_senses, bool, 0400);
MODULE_PARM_DESC(feedback_swap_senses, "Exchange the two stock feedback source selectors");

static unsigned long mi2s_active_config[] = {
	PIN_CONF_PACKED(PIN_CONFIG_DRIVE_STRENGTH, 4),
	PIN_CONF_PACKED(PIN_CONFIG_BIAS_DISABLE, 0),
};

static unsigned long mi2s_idle_config[] = {
	PIN_CONF_PACKED(PIN_CONFIG_DRIVE_STRENGTH, 2),
	PIN_CONF_PACKED(PIN_CONFIG_BIAS_PULL_DOWN, 1),
	PIN_CONF_PACKED(PIN_CONFIG_INPUT_ENABLE, 1),
};

#define MI2S_PIN(group, function) \
	PIN_MAP_MUX_GROUP(CARD_PROBE_NAME, MI2S_PLAYBACK, TLMM_NAME, group, function), \
	PIN_MAP_CONFIGS_GROUP(CARD_PROBE_NAME, MI2S_PLAYBACK, TLMM_NAME, group, mi2s_active_config), \
	PIN_MAP_MUX_GROUP(CARD_PROBE_NAME, MI2S_IDLE, TLMM_NAME, group, "gpio"), \
	PIN_MAP_CONFIGS_GROUP(CARD_PROBE_NAME, MI2S_IDLE, TLMM_NAME, group, mi2s_idle_config)

static const struct pinctrl_map mi2s_maps[] = {
	MI2S_PIN("gpio121", "i2s1_sck"),
	MI2S_PIN("gpio123", "i2s1_ws"),
	MI2S_PIN("gpio122", "i2s1_data0"),
};

static const struct pinctrl_map mi2s_sd1_maps[] = {
	MI2S_PIN("gpio121", "i2s1_sck"),
	MI2S_PIN("gpio123", "i2s1_ws"),
	MI2S_PIN("gpio124", "i2s1_data1"),
};

static const struct pinctrl_map mi2s_feedback_maps[] = {
	MI2S_PIN("gpio121", "i2s1_sck"),
	MI2S_PIN("gpio123", "i2s1_ws"),
	MI2S_PIN("gpio124", "i2s1_data1"),
	MI2S_PIN("gpio122", "i2s1_data0"),
};

static void opd2515_mi2s_idle(struct device *dev, struct opd2515_card_probe *probe)
{
	if (probe->pins && pinctrl_select_state(probe->pins, probe->idle))
		dev_warn(dev, "could not return secondary MI2S pins to idle\n");
}

static int opd2515_check_tfa_clock(struct regmap *map, unsigned int channel,
				   struct device *dev)
{
	unsigned int value;
	int ret;

	ret = regmap_read(map, 0x03, &value);
	if (ret)
		return ret;
	if (value != 0x9866)
		return -ENODEV;

	ret = regmap_read(map, TFA_CTRL, &value);
	if (ret)
		return ret;
	if ((value & (TFA_PWDN | TFA_OUTPUT_ENABLE)) != TFA_PWDN)
		return -EBUSY;

	ret = regmap_read(map, 0x21, &value);
	if (ret)
		return ret;
	/* The second wire may be a return lane. Keep amplifier transmitters off. */
	if (playback_sd1 && (value & GENMASK(6, 4)))
		return -EBUSY;

	/* Stock 64 bit clocks per frame, 32-bit slots and slot 0/1. */
	ret = regmap_update_bits(map, 0x20, GENMASK(15, 6), 0x2f00);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, 0x21, GENMASK(11, 8), channel << 8);
	if (ret)
		return ret;
	if (stock_tdm_input) {
		/* Stock speaker profile takes the other slot on TDM input 1. */
		ret = regmap_update_bits(map, 0x21, GENMASK(15, 12) | BIT(3),
					 (channel ^ 1) << 12 | BIT(3));
		if (ret)
			return ret;
	}
	if (receiver_configured) {
		ret = regmap_update_bits(map, TFA_CTRL1, TFA_MANSCONF, TFA_MANSCONF);
		if (ret)
			return ret;
	}

	/* Wake the input receiver with both class-D and boost disabled. */
	ret = regmap_update_bits(map, TFA_CTRL, TFA_PWDN | TFA_OUTPUT_ENABLE, 0);
	if (ret)
		return ret;

	ret = regmap_read_poll_timeout(map, TFA_RX_STATUS, value,
				       (value & (TFA_CLOCK_LOCK | TFA_INTERFACE_ERROR)) ==
				       TFA_CLOCK_LOCK, 1500, 75000);
	dev_info(dev, "amplifier slot %u receiver status=%#06x rc=%d\n",
		 channel, value, ret);
	if (ret == -ETIMEDOUT && !regmap_read(map, 0x12, &value))
		dev_info(dev, "amplifier slot %u manager status=%#06x\n", channel, value);
	return ret;
}

static bool opd2515_amp_fault(unsigned int alarms)
{
	return (alarms & TFA_VOLTAGE_TEMP_OK) != TFA_VOLTAGE_TEMP_OK ||
	       (alarms & TFA_OUTPUT_FAULTS);
}

static int opd2515_enable_feedback(struct regmap *map, unsigned int slot)
{
	unsigned int sense_map = feedback_swap_senses ? 0x08a4 : 0x0914;
	int ret;

	/* Stock sensed-value map, with one return slot per amplifier. */
	ret = regmap_update_bits(map, 0x68, GENMASK(11, 10) | GENMASK(9, 7) |
				 GENMASK(6, 4) | GENMASK(2, 0), sense_map);
	if (ret)
		return ret;
	ret = regmap_update_bits(map, 0x22, GENMASK(3, 0), slot);
	if (ret)
		return ret;
	return regmap_update_bits(map, 0x21, GENMASK(6, 4), BIT(4));
}

struct opd2515_audition_amp {
	struct regmap *map;
	unsigned int original_idle;
	unsigned int alarms;
	unsigned int status;
	bool touched;
};

static int opd2515_audition_check(struct opd2515_audition_amp *amp)
{
	int ret;

	ret = regmap_read(amp->map, TFA_ALARMS, &amp->alarms);
	if (ret)
		return ret;
	ret = regmap_read(amp->map, TFA_RX_STATUS, &amp->status);
	if (ret)
		return ret;
	if (opd2515_amp_fault(amp->alarms) ||
	    (amp->status & (TFA_INTERFACE_ERROR | TFA_CLIPPING)) ||
	    (amp->status & TFA_CLOCK_LOCK) != TFA_CLOCK_LOCK)
		return -EIO;
	return 0;
}

static void opd2515_audition_stop(struct device *dev,
				  struct opd2515_audition_amp *amp,
				  unsigned int slot, int result)
{
	unsigned int control = 0;
	int off, idle_restore = 0;

	off = regmap_update_bits(amp->map, TFA_CTRL,
				 TFA_PWDN | TFA_OUTPUT_ENABLE, TFA_PWDN);
	if (stock_idle_power)
		idle_restore = regmap_update_bits(amp->map, 0x60, GENMASK(15, 14),
						  amp->original_idle & GENMASK(15, 14));
	if (!off)
		off = regmap_read(amp->map, TFA_CTRL, &control);
	dev_info(dev, "speaker pulse ended: slot=%u alarms=%#06x status=%#06x rc=%d off=%d control=%#06x idle_restore=%d\n",
		 slot, amp->alarms, amp->status, result, off, control, idle_restore);
}

static bool opd2515_output_active(struct opd2515_card_probe *probe)
{
	return READ_ONCE(probe->playback_running) &&
	       (!auto_feedback_audition || READ_ONCE(probe->capture_running));
}

static void opd2515_pulse_amp(struct opd2515_card_probe *probe)
{
	struct device *dev = probe->card.dev;
	struct opd2515_audition_amp amps[2] = {};
	unsigned int first = output_slot == 2 ? 0 : output_slot;
	unsigned int last = output_slot == 2 ? 1 : output_slot;
	unsigned long end;
	unsigned int i, slot;
	int ret = 0;

	for (slot = first; slot <= last; slot++) {
		struct opd2515_audition_amp *amp = &amps[slot];

		amp->map = probe->tfa[slot];
		ret = opd2515_audition_check(amp);
		if (!ret && stock_idle_power)
			ret = regmap_read(amp->map, 0x60, &amp->original_idle);
		if (ret) {
			dev_warn(dev, "speaker pulse skipped: slot=%u alarms=%#06x status=%#06x rc=%d\n",
				 slot, amp->alarms, amp->status, ret);
			return;
		}
	}

	for (slot = first; slot <= last && !ret &&
	     opd2515_output_active(probe); slot++) {
		struct opd2515_audition_amp *amp = &amps[slot];

		amp->touched = true;
		ret = regmap_update_bits(amp->map, TFA_CTRL, TFA_OUTPUT_ENABLE, TFA_AMPE);
		/* Stock tfa98xx.cnt speaker profile: IPM (0x60e1) = 1. */
		if (!ret && stock_idle_power)
			ret = regmap_update_bits(amp->map, 0x60, GENMASK(15, 14), BIT(14));
	}

	end = jiffies + msecs_to_jiffies(audition_seconds ?
					 min(audition_seconds, 60U) * 1000 : 650);
	for (i = 0; !ret && opd2515_output_active(probe) &&
	     (continuous_feedback || time_before(jiffies, end)); i++) {
		if ((audition_seconds || continuous_feedback) && i >= 10)
			msleep(40);
		else
			usleep_range(8000, 10000);
		if (!opd2515_output_active(probe))
			break;
		for (slot = first; slot <= last && !ret; slot++) {
			struct opd2515_audition_amp *amp = &amps[slot];
			unsigned int idle_status;

			ret = opd2515_audition_check(amp);
			if (sample_activity && !ret && i % 6 == 3 &&
			    !regmap_read(amp->map, 0x6e, &idle_status))
				dev_info(dev, "speaker activity: slot=%u status=%#06x idle=%#06x\n",
					 slot, amp->status, idle_status);
			if (!ret && i == 9)
				dev_info(dev, "speaker pulse active: slot=%u status=%#06x output=%#x\n",
					 slot, amp->status,
					 (unsigned int)(amp->status & TFA_OUTPUT_STATUS));
		}
	}

	for (slot = first; slot <= last; slot++)
		if (amps[slot].touched)
			opd2515_audition_stop(dev, &amps[slot], slot, ret);
}

static void opd2515_amp_clock_work(struct work_struct *work)
{
	struct opd2515_card_probe *probe =
		container_of(to_delayed_work(work), struct opd2515_card_probe, amp_clock_work);
	struct device *dev = probe->card.dev;
	unsigned int feedback_slots = 0;
	int i, ret;

	ret = regulator_enable(probe->amp_supply);
	if (ret) {
		dev_err(dev, "amplifier clock test supply failed: %d\n", ret);
		return;
	}

	usleep_range(5000, 6000);
	for (i = 0; i < ARRAY_SIZE(probe->resets); i++)
		gpiod_set_value_cansleep(probe->resets[i], 0);
	usleep_range(5000, 6000);

	for (i = 0; i < ARRAY_SIZE(probe->tfa); i++) {
		ret = opd2515_check_tfa_clock(probe->tfa[i], i, dev);
		if (ret)
			dev_err(dev, "amplifier slot %d clock test failed: %d\n", i, ret);
		if (ret && (READ_ONCE(pulse_output) || ret != -ETIMEDOUT))
			break;
	}

	if (!ret && auto_feedback_audition && opd2515_output_active(probe)) {
		for (i = 0; i < ARRAY_SIZE(probe->tfa); i++) {
			ret = opd2515_enable_feedback(probe->tfa[i], i);
			if (ret) {
				dev_err(dev, "speaker feedback enable failed: slot=%d rc=%d\n", i, ret);
				break;
			}
			feedback_slots |= BIT(i);
		}
		if (!ret)
			opd2515_pulse_amp(probe);
	} else if (!ret && receiver_configured &&
	    (!feedback_capture || feedback_probe) && xchg(&pulse_output, false)) {
		if (feedback_probe)
			ret = opd2515_enable_feedback(probe->tfa[output_slot], output_slot);
		if (!ret)
			opd2515_pulse_amp(probe);
		else
			dev_warn(dev, "speaker feedback enable failed: %d\n", ret);
		if (feedback_probe &&
		    regmap_update_bits(probe->tfa[output_slot], 0x21, GENMASK(6, 4), 0))
			dev_warn(dev, "speaker feedback will be disabled by reset\n");
	}

	for (i = 0; i < ARRAY_SIZE(probe->tfa); i++)
		if ((feedback_slots & BIT(i)) &&
		    regmap_update_bits(probe->tfa[i], 0x21, GENMASK(6, 4), 0))
			dev_warn(dev, "speaker feedback slot %d will be disabled by reset\n", i);

	for (i = 0; i < ARRAY_SIZE(probe->resets); i++)
		gpiod_set_value_cansleep(probe->resets[i], 1);
	if (regulator_disable(probe->amp_supply))
		dev_warn(dev, "could not release amplifier supply\n");
}

static void opd2515_cancel_amp_work(void *data)
{
	struct opd2515_card_probe *probe = data;

	cancel_delayed_work_sync(&probe->amp_clock_work);
}

static int opd2515_bus_start(struct opd2515_card_probe *probe)
{
	struct device *dev = probe->card.dev;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(probe->resets); i++) {
		ret = gpiod_get_value_cansleep(probe->resets[i]);
		if (ret != 1)
			return dev_err_probe(dev, ret < 0 ? ret : -EIO,
					     "amplifier reset %d is not asserted\n", i);
	}

	probe->original_rate = clk_get_rate(probe->bclk);
	ret = clk_set_rate(probe->bclk, SPEAKER_RATE * SPEAKER_CHANNELS * SPEAKER_SLOT_WIDTH);
	if (ret)
		return ret;

	ret = clk_prepare_enable(probe->bclk);
	if (ret)
		goto restore_rate;

	if (probe->pins) {
		ret = pinctrl_select_state(probe->pins, probe->active);
		if (ret) {
			opd2515_mi2s_idle(dev, probe);
			clk_disable_unprepare(probe->bclk);
			goto restore_rate;
		}
	}

	return 0;

restore_rate:
	if (probe->original_rate && clk_set_rate(probe->bclk, probe->original_rate))
		dev_warn(dev, "could not restore secondary MI2S clock rate\n");

	return ret;
}

static void opd2515_bus_stop(struct opd2515_card_probe *probe)
{
	if (verify_amps) {
		WRITE_ONCE(probe->playback_running, false);
		cancel_delayed_work_sync(&probe->amp_clock_work);
	}
	opd2515_mi2s_idle(probe->card.dev, probe);
	clk_disable_unprepare(probe->bclk);
	if (probe->original_rate && clk_set_rate(probe->bclk, probe->original_rate))
		dev_warn(probe->card.dev, "could not restore secondary MI2S clock rate\n");
}

static int opd2515_be_startup(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);

	return opd2515_bus_start(snd_soc_card_get_drvdata(rtd->card));
}

static void opd2515_be_shutdown(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);

	opd2515_bus_stop(snd_soc_card_get_drvdata(rtd->card));
}

int opd2515_speaker_direct_clock(bool enable);
int opd2515_speaker_direct_clock(bool enable)
{
	struct opd2515_card_probe *probe;
	int ret = 0;

	if (!direct_graph || !card_device)
		return -ENODEV;
	device_lock(&card_device->dev);
	probe = platform_get_drvdata(card_device);
	if (!probe) {
		ret = -ENODEV;
	} else if (enable) {
		ret = opd2515_bus_start(probe);
	} else {
		opd2515_bus_stop(probe);
	}
	device_unlock(&card_device->dev);
	return ret;
}
EXPORT_SYMBOL_GPL(opd2515_speaker_direct_clock);

int opd2515_speaker_direct_check(void);
int opd2515_speaker_direct_check(void)
{
	struct opd2515_card_probe *probe;
	int i, ret, off;

	if (!direct_graph || !verify_amps || !card_device)
		return -ENODEV;
	device_lock(&card_device->dev);
	probe = platform_get_drvdata(card_device);
	ret = -ENODEV;
	if (!probe)
		goto unlock;
	ret = regulator_enable(probe->amp_supply);
	if (ret)
		goto unlock;
	usleep_range(5000, 6000);
	for (i = 0; i < ARRAY_SIZE(probe->resets); i++)
		gpiod_set_value_cansleep(probe->resets[i], 0);
	usleep_range(5000, 6000);
	for (i = 0; i < ARRAY_SIZE(probe->tfa) && !ret; i++)
		ret = opd2515_check_tfa_clock(probe->tfa[i], i, &card_device->dev);
	for (i = 0; i < ARRAY_SIZE(probe->resets); i++)
		gpiod_set_value_cansleep(probe->resets[i], 1);
	off = regulator_disable(probe->amp_supply);
	dev_info(&card_device->dev, "direct receiver check rc=%d supply release=%d\n", ret, off);
	ret = ret ?: off;
unlock:
	device_unlock(&card_device->dev);
	return ret;
}
EXPORT_SYMBOL_GPL(opd2515_speaker_direct_check);

int opd2515_speaker_direct_pulse(bool enable);
int opd2515_speaker_direct_pulse(bool enable)
{
	struct opd2515_card_probe *probe;
	int ret = 0;

	if (!direct_graph || !feedback_probe || !card_device)
		return -ENODEV;
	device_lock(&card_device->dev);
	probe = platform_get_drvdata(card_device);
	if (!probe) {
		ret = -ENODEV;
	} else if (enable) {
		WRITE_ONCE(probe->playback_running, true);
		WRITE_ONCE(pulse_output, true);
		if (!schedule_delayed_work(&probe->amp_clock_work, 0))
			ret = -EBUSY;
	} else {
		WRITE_ONCE(probe->playback_running, false);
		cancel_delayed_work_sync(&probe->amp_clock_work);
		WRITE_ONCE(pulse_output, false);
	}
	device_unlock(&card_device->dev);
	return ret;
}
EXPORT_SYMBOL_GPL(opd2515_speaker_direct_pulse);

static int opd2515_be_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct opd2515_card_probe *probe = snd_soc_card_get_drvdata(rtd->card);

	if (auto_feedback_audition) {
		bool *running = substream->stream == SNDRV_PCM_STREAM_CAPTURE ?
				&probe->capture_running : &probe->playback_running;

		switch (cmd) {
		case SNDRV_PCM_TRIGGER_START:
		case SNDRV_PCM_TRIGGER_RESUME:
		case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
			WRITE_ONCE(*running, true);
			if (opd2515_output_active(probe))
				mod_delayed_work(system_wq, &probe->amp_clock_work, msecs_to_jiffies(80));
			break;
		case SNDRV_PCM_TRIGGER_STOP:
		case SNDRV_PCM_TRIGGER_SUSPEND:
		case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
			WRITE_ONCE(*running, false);
			cancel_delayed_work_sync(&probe->amp_clock_work);
			break;
		}
		return 0;
	}

	if (verify_amps) {
		if (cmd == SNDRV_PCM_TRIGGER_START) {
			WRITE_ONCE(probe->playback_running, true);
			schedule_delayed_work(&probe->amp_clock_work, msecs_to_jiffies(80));
		} else if (cmd == SNDRV_PCM_TRIGGER_STOP) {
			WRITE_ONCE(probe->playback_running, false);
			cancel_delayed_work(&probe->amp_clock_work);
		}
	}

	return 0;
}

static const struct snd_soc_ops opd2515_be_ops = {
	.startup = opd2515_be_startup,
	.shutdown = opd2515_be_shutdown,
	.trigger = opd2515_be_trigger,
};

static const struct snd_soc_ops opd2515_feedback_ops = {
	.trigger = opd2515_be_trigger,
};

static int opd2515_be_fixup(struct snd_soc_pcm_runtime *rtd,
			   struct snd_pcm_hw_params *params)
{
	struct snd_interval *rate = hw_param_interval(params, SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params, SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_mask *format = hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT);

	rate->min = rate->max = SPEAKER_RATE;
	channels->min = channels->max = SPEAKER_CHANNELS;
	snd_mask_none(format);
	snd_mask_set_format(format, SNDRV_PCM_FORMAT_S32_LE);

	return 0;
}

static void opd2515_put_node(void *node)
{
	of_node_put(node);
}

static void opd2515_put_clk(void *clk)
{
	clk_put(clk);
}

static void opd2515_put_amp(void *amp)
{
	put_device(&((struct i2c_client *)amp)->dev);
}

static void opd2515_put_regmap(void *map)
{
	regmap_exit(map);
}

static void opd2515_put_supply(void *supply)
{
	regulator_put(supply);
}

static int opd2515_add_amp(struct opd2515_card_probe *probe, const char *path,
			    unsigned int channel)
{
	static const struct regmap_config config = {
		.reg_bits = 8,
		.val_bits = 16,
		.val_format_endian = REGMAP_ENDIAN_BIG,
	};
	struct device_node *node __free(device_node) = of_find_node_by_path(path);
	struct device *dev = probe->card.dev;
	struct i2c_client *amp;
	int ret;

	if (!node)
		return -ENODEV;
	amp = of_find_i2c_device_by_node(node);
	if (!amp)
		return -EPROBE_DEFER;
	ret = devm_add_action_or_reset(dev, opd2515_put_amp, amp);
	if (ret)
		return ret;
	if (amp->addr != 0x34 + channel || READ_ONCE(amp->dev.driver))
		return -EBUSY;
	probe->tfa[channel] = regmap_init_i2c(amp, &config);
	if (IS_ERR(probe->tfa[channel]))
		return PTR_ERR(probe->tfa[channel]);
	ret = devm_add_action_or_reset(dev, opd2515_put_regmap, probe->tfa[channel]);
	if (ret || channel)
		return ret;
	probe->amp_supply = regulator_get(&amp->dev, "vdd");
	if (IS_ERR(probe->amp_supply))
		return PTR_ERR(probe->amp_supply);

	return devm_add_action_or_reset(dev, opd2515_put_supply, probe->amp_supply);
}

static struct gpio_desc *opd2515_hold_amp_reset(struct device *dev, const char *path)
{
	struct device_node *node __free(device_node) = of_find_node_by_path(path);
	struct gpio_desc *reset;
	int ret;

	if (!node || !of_device_is_compatible(node, "opd2515,tfa986x-identify"))
		return ERR_PTR(-ENODEV);

	reset = devm_fwnode_gpiod_get_index(dev, of_fwnode_handle(node), "reset", 0,
					   GPIOD_ASIS, "opd2515-speaker-silent-test");
	if (IS_ERR(reset))
		return reset;
	if (!gpiod_is_active_low(reset))
		return ERR_PTR(-EINVAL);

	ret = gpiod_direction_output(reset, 1);
	return ret ? ERR_PTR(ret) : reset;
}

static int opd2515_card_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct opd2515_card_probe *probe;
	struct device_node *apm, *lpass;
	struct device_node *clock_node __free(device_node) = NULL;
	struct of_phandle_args bclk_spec = {};
	int ret;

	probe = devm_kzalloc(dev, sizeof(*probe), GFP_KERNEL);
	if (!probe)
		return -ENOMEM;

	/* The DSP test runs while both physical amplifiers are held in reset. */
	probe->resets[0] = opd2515_hold_amp_reset(dev, "/soc@0/geniqup@19c0000/i2c@1990000/amplifier@34");
	if (IS_ERR(probe->resets[0]))
		return dev_err_probe(dev, PTR_ERR(probe->resets[0]), "hold amplifier 0x34 in reset\n");
	probe->resets[1] = opd2515_hold_amp_reset(dev, "/soc@0/geniqup@19c0000/i2c@1990000/amplifier@35");
	if (IS_ERR(probe->resets[1]))
		return dev_err_probe(dev, PTR_ERR(probe->resets[1]), "hold amplifier 0x35 in reset\n");

	if (route_pins) {
		probe->pins = devm_pinctrl_get(dev);
		if (IS_ERR(probe->pins))
			return dev_err_probe(dev, PTR_ERR(probe->pins), "get secondary MI2S pinctrl\n");
		probe->active = pinctrl_lookup_state(probe->pins, MI2S_PLAYBACK);
		if (IS_ERR(probe->active))
			return PTR_ERR(probe->active);
		probe->idle = pinctrl_lookup_state(probe->pins, MI2S_IDLE);
		if (IS_ERR(probe->idle))
			return PTR_ERR(probe->idle);
	}

	apm = of_find_compatible_node(NULL, NULL, "qcom,q6apm");
	if (!apm)
		return -ENODEV;
	ret = devm_add_action_or_reset(dev, opd2515_put_node, apm);
	if (ret)
		return ret;

	lpass = of_get_compatible_child(apm, "qcom,q6apm-lpass-dais");
	if (!lpass)
		return -ENODEV;
	ret = devm_add_action_or_reset(dev, opd2515_put_node, lpass);
	if (ret)
		return ret;

	clock_node = of_find_compatible_node(NULL, NULL, "qcom,q6prm-lpass-clocks");
	if (!clock_node)
		return -ENODEV;
	bclk_spec.np = clock_node;
	bclk_spec.args_count = 2;
	bclk_spec.args[0] = LPASS_CLK_ID_SEC_MI2S_IBIT;
	bclk_spec.args[1] = LPASS_CLK_ATTRIBUTE_COUPLE_NO;
	probe->bclk = of_clk_get_from_provider(&bclk_spec);
	if (IS_ERR(probe->bclk))
		return dev_err_probe(dev, PTR_ERR(probe->bclk), "get secondary MI2S clock\n");
	ret = devm_add_action_or_reset(dev, opd2515_put_clk, probe->bclk);
	if (ret)
		return ret;

	probe->cpu[0].of_node = lpass;
	probe->cpu[0].dai_name = "SEC_MI2S_RX";
	probe->platform.of_node = apm;
	probe->links[0] = (struct snd_soc_dai_link) {
		.name = "SECONDARY_MI2S_RX",
		.stream_name = "SECONDARY_MI2S_RX",
		.id = SECONDARY_MI2S_RX,
		.cpus = &probe->cpu[0],
		.num_cpus = 1,
		.codecs = &snd_soc_dummy_dlc,
		.num_codecs = 1,
		.platforms = &probe->platform,
		.num_platforms = 1,
		.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_BC_FC,
		.no_pcm = 1,
		.playback_only = 1,
		.ignore_pmdown_time = 1,
		.nonatomic = 1,
		.be_hw_params_fixup = opd2515_be_fixup,
		.ops = &opd2515_be_ops,
	};
	if (feedback_capture) {
		probe->cpu[1].of_node = lpass;
		probe->cpu[1].dai_name = "SEC_MI2S_TX";
		probe->links[1] = (struct snd_soc_dai_link) {
			.name = "SECONDARY_MI2S_TX",
			.stream_name = "SECONDARY_MI2S_TX",
			.id = SECONDARY_MI2S_TX,
			.cpus = &probe->cpu[1],
			.num_cpus = 1,
			.codecs = &snd_soc_dummy_dlc,
			.num_codecs = 1,
			.platforms = &probe->platform,
			.num_platforms = 1,
			.dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_BC_FC,
			.no_pcm = 1,
			.capture_only = 1,
			.nonatomic = 1,
			.be_hw_params_fixup = opd2515_be_fixup,
			.ops = auto_feedback_audition ? &opd2515_feedback_ops : NULL,
		};
	}
	probe->card = (struct snd_soc_card) {
		.name = "OPD2515-Speaker",
		.driver_name = "molokai",
		.owner = THIS_MODULE,
		.dev = dev,
		.dai_link = probe->links,
		.num_links = feedback_capture ? 2 : 1,
	};
	if (verify_amps) {
		ret = opd2515_add_amp(probe, "/soc@0/geniqup@19c0000/i2c@1990000/amplifier@34", 0);
		if (ret)
			return dev_err_probe(dev, ret, "get amplifier 0x34 for clock test\n");
		ret = opd2515_add_amp(probe, "/soc@0/geniqup@19c0000/i2c@1990000/amplifier@35", 1);
		if (ret)
			return dev_err_probe(dev, ret, "get amplifier 0x35 for clock test\n");
		INIT_DELAYED_WORK(&probe->amp_clock_work, opd2515_amp_clock_work);
		ret = devm_add_action_or_reset(dev, opd2515_cancel_amp_work, probe);
		if (ret)
			return ret;
	}
	snd_soc_card_set_drvdata(&probe->card, probe);
	if (direct_graph) {
		platform_set_drvdata(pdev, probe);
		return 0;
	}

	return devm_snd_soc_register_card(dev, &probe->card);
}

static struct platform_driver opd2515_card_driver = {
	.probe = opd2515_card_probe,
	.driver = {
		.name = CARD_PROBE_NAME,
	},
};

static int __init opd2515_card_init(void)
{
	int ret;

	if (!of_machine_is_compatible("oppo,opd2515"))
		return -ENODEV;
	if (continuous_feedback && (!auto_feedback_audition || audition_seconds))
		return -EINVAL;
	if (verify_amps && !route_pins)
		return -EINVAL;
	if (direct_graph && (!route_pins || !feedback_capture || pulse_output))
		return -EINVAL;
	if (output_slot > 2)
		return -EINVAL;
	if (feedback_capture && (!playback_sd1 || !route_pins ||
				 (pulse_output && !feedback_probe)))
		return -EINVAL;
	if (feedback_probe && (!feedback_capture || !verify_amps ||
			       output_slot > 1 || !audition_seconds ||
			       audition_seconds > 8))
		return -EINVAL;
	if (auto_feedback_audition && (!feedback_capture || !verify_amps ||
	    !receiver_configured || direct_graph || feedback_probe || pulse_output ||
	    output_slot != 2 || (!audition_seconds && !continuous_feedback) ||
	    audition_seconds > 40))
		return -EINVAL;

	if (route_pins) {
		if (feedback_capture)
			ret = pinctrl_register_mappings(mi2s_feedback_maps,
							ARRAY_SIZE(mi2s_feedback_maps));
		else if (playback_sd1)
			ret = pinctrl_register_mappings(mi2s_sd1_maps, ARRAY_SIZE(mi2s_sd1_maps));
		else
			ret = pinctrl_register_mappings(mi2s_maps, ARRAY_SIZE(mi2s_maps));
		if (ret)
			return ret;
	}

	/* Direct graph probes have no snd_soc_card as driver data. */
	if (!direct_graph)
		opd2515_card_driver.driver.pm = &snd_soc_pm_ops;
	ret = platform_driver_register(&opd2515_card_driver);
	if (ret)
		goto unregister_pins;

	card_device = platform_device_register_simple(CARD_PROBE_NAME,
						      PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(card_device)) {
		ret = PTR_ERR(card_device);
		platform_driver_unregister(&opd2515_card_driver);
		goto unregister_pins;
	}

	return 0;

unregister_pins:
	if (route_pins)
		pinctrl_unregister_mappings(feedback_capture ? mi2s_feedback_maps :
					    playback_sd1 ? mi2s_sd1_maps : mi2s_maps);
	return ret;
}
module_init(opd2515_card_init);

static void __exit opd2515_card_exit(void)
{
	platform_device_unregister(card_device);
	platform_driver_unregister(&opd2515_card_driver);
	if (route_pins)
		pinctrl_unregister_mappings(feedback_capture ? mi2s_feedback_maps :
					    playback_sd1 ? mi2s_sd1_maps : mi2s_maps);
}
module_exit(opd2515_card_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OPD2515 secondary MI2S AudioReach card with amp reset held");
