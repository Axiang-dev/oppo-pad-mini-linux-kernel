// SPDX-License-Identifier: GPL-2.0-only
/* OPD2515 OTG test support, included by ucsi_glink.c. */
#include <linux/cleanup.h>
#include <linux/iio/consumer.h>
#include <linux/sysfs.h>
#include <linux/usb/role.h>

#define OPD_OTG_NOTIFY		0x07
#define OPD_OTG_ATTACH		0x50
#define OPD_OTG_DETACH		0x51
#define OPD_OTG_CID_EVENT	0x53
#define OPD_OTG_SET		0x300
#define OPD_OTG_GET		0x301
#define OPD_OTG_AP_ENABLE	12
#define OPD_OTG_CID_STATUS	16
#define OPD_OTG_REDETECT_MS	500
#define OPD_OTG_STARTUP_CHECK_MS	2000
#define OPD_OTG_ENABLE		19
#define OPD_OTG_CURRENT		59
#define OPD_OTG_TRIAL_MA	500
#define OPD_OTG_ROLE_POLL_MS	5
/* Match the UCSI command timeout while DWC3 commits the host role. */
#define OPD_OTG_ROLE_TIMEOUT_MS	5000
#define OPD_OTG_POLL_MS		200

/* The stock 855 table reports 57 C at 375 mV after truncation to mV. */
#define OPD_OTG_MIN_UV		376000
#define OPD_OTG_MAX_UV		1725000

struct opd_otg_req {
	struct pmic_glink_hdr hdr;
	__le32 battery_id;
	__le32 property;
	__le32 value;
};

struct opd_otg_reply {
	struct pmic_glink_hdr hdr;
	__le32 property;
	__le32 value;
	__le32 status;
};

struct opd_otg_state {
	struct device *dev;
	struct pmic_glink_client *client;
	struct iio_channel *left;
	struct iio_channel *right;
	struct usb_role_switch *role_switch;
	struct delayed_work work;
	spinlock_t lock;
	struct completion ack;
	u32 pending;
	u32 pending_opcode;
	u32 reply_value;
	unsigned long redetect_at;
	unsigned long role_wait_until;
	u32 role_wait_epoch;
	bool role_wait_started;
	bool redetect_pending;
	bool redetect_used;
	u8 cid_retries;
	bool connected;
	bool connector_known;
	s32 status;
	bool online;
	bool request;
	bool source_host;
	u32 epoch;
	u32 attempt_epoch;
	/* Serialised by work, with teardown only after draining work. */
	bool attempted;
	bool output_possible;
	bool stopping;
	bool timed_out;
	bool report_output;
	struct device_attribute output_attr;
	struct attribute *output_attrs[2];
	struct attribute_group output_group;
};

static bool opd2515_otg_enable;
module_param(opd2515_otg_enable, bool, 0444);
MODULE_PARM_DESC(opd2515_otg_enable, "Enable OPD2515 hub power management");

/* Older ArmadaOS roots still pass this parameter when loading UCSI. */
static unsigned int opd2515_otg_trial;
module_param(opd2515_otg_trial, uint, 0444);
MODULE_PARM_DESC(opd2515_otg_trial, "Legacy OPD2515 selector: 0 inactive, 1 dry run, 2 powered");

static bool opd_otg_powered(void)
{
	return opd2515_otg_trial != 1 &&
	       (opd2515_otg_enable || opd2515_otg_trial == 2);
}

static ssize_t otg_output_possible_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	struct opd_otg_state *otg = container_of(attr, struct opd_otg_state, output_attr);

	return sysfs_emit(buf, "%u\n", READ_ONCE(otg->output_possible));
}

static void opd_otg_set_output_possible(struct opd_otg_state *otg, bool possible)
{
	WRITE_ONCE(otg->output_possible, possible);
	if (otg->report_output)
		sysfs_notify(&otg->dev->kobj, NULL, "otg_output_possible");
}

static bool opd_otg_requested(struct opd_otg_state *otg)
{
	guard(spinlock_irqsave)(&otg->lock);
	return otg->online && otg->request && otg->source_host &&
	       (!otg->attempted || otg->epoch == otg->attempt_epoch);
}

/* Called with the OTG state lock held. The worker checks the current
 * connection state again before reading CID or requesting a retry.
 */
static void opd_otg_queue_cid_check(struct opd_otg_state *otg, unsigned int delay_ms)
{
	unsigned long delay = msecs_to_jiffies(delay_ms);
	unsigned long deadline = jiffies + delay;

	if (!opd_otg_powered() || !otg->online || otg->request ||
	    otg->connected || otg->redetect_used || otg->output_possible ||
	    otg->stopping || otg->timed_out)
		return;

	if (otg->redetect_pending) {
		/* A fresh CID notification can preempt a long startup backoff.
		 * Keep the original read budget and never defer an earlier check.
		 */
		if (time_before(deadline, otg->redetect_at)) {
			otg->redetect_at = deadline;
			mod_delayed_work(system_percpu_wq, &otg->work, 0);
		}
		return;
	}

	otg->redetect_pending = true;
	otg->cid_retries = 0;
	otg->redetect_at = deadline;
	queue_delayed_work(system_percpu_wq, &otg->work, delay);
}

static void opd_otg_status(struct opd_otg_state *otg, bool connected,
			   bool source_host)
{
	if (!otg)
		return;

	guard(spinlock_irqsave)(&otg->lock);
	/* UCSI may report a disconnect even when GLINK lost its detach. */
	if (otg->connected && !connected) {
		otg->request = false;
		otg->redetect_used = false;
		otg->redetect_pending = false;
		otg->epoch++;
	} else if (otg->source_host && !source_host) {
		otg->epoch++;
	}
	otg->connected = connected;
	if (connected) {
		otg->redetect_pending = false;
	} else if (!otg->connector_known) {
		/* A hub present at boot may never generate a CID notification. */
		opd_otg_queue_cid_check(otg, OPD_OTG_STARTUP_CHECK_MS);
	}
	otg->connector_known = true;
	otg->source_host = source_host;
	mod_delayed_work(system_percpu_wq, &otg->work, 0);
}

static void opd_otg_message(const void *data, size_t len, void *priv)
{
	const struct pmic_glink_hdr *hdr = data;
	const struct opd_otg_reply *reply = data;
	struct opd_otg_state *otg = priv;
	u32 opcode = le32_to_cpu(hdr->opcode);
	u32 event;

	guard(spinlock_irqsave)(&otg->lock);
	if (opcode == OPD_OTG_NOTIFY && len == sizeof(*hdr) + sizeof(__le32)) {
		event = le32_to_cpu(reply->property);
		if (event == OPD_OTG_ATTACH || event == OPD_OTG_DETACH) {
			otg->request = event == OPD_OTG_ATTACH;
			otg->redetect_pending = false;
			if (!otg->request) {
				otg->redetect_used = false;
				otg->source_host = false;
				otg->epoch++;
			}
			mod_delayed_work(system_percpu_wq, &otg->work, 0);
		} else if (event == OPD_OTG_CID_EVENT) {
			opd_otg_queue_cid_check(otg, OPD_OTG_REDETECT_MS);
		}
	} else if (opcode == otg->pending_opcode && len == sizeof(*reply) &&
		   le32_to_cpu(hdr->type) == MSG_TYPE_REQ_RESP && otg->pending &&
		   le32_to_cpu(reply->property) == otg->pending) {
		otg->pending = 0;
		otg->reply_value = le32_to_cpu(reply->value);
		otg->status = (s32)le32_to_cpu(reply->status);
		complete(&otg->ack);
	}
}

static void opd_otg_service(void *priv, int state)
{
	struct opd_otg_state *otg = priv;

	guard(spinlock_irqsave)(&otg->lock);
	otg->online = state == SERVREG_SERVICE_STATE_UP;
	otg->connected = false;
	otg->connector_known = false;
	otg->redetect_pending = false;
	otg->redetect_used = false;
	otg->request = false;
	otg->source_host = false;
	otg->epoch++;
	if (otg->pending) {
		otg->pending = 0;
		otg->status = -ECONNRESET;
		complete(&otg->ack);
	}
	mod_delayed_work(system_percpu_wq, &otg->work, 0);
}

static bool opd_otg_can_redetect(struct opd_otg_state *otg, u32 epoch)
{
	return otg->online && !otg->connected && !otg->request &&
	       !otg->output_possible && !otg->stopping && !otg->timed_out &&
	       otg->epoch == epoch;
}

static int opd_otg_transfer(struct opd_otg_state *otg, u32 opcode,
			    u32 property, u32 value, u32 epoch)
{
	struct opd_otg_req req = {
		.hdr = {
			.owner = cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type = cpu_to_le32(MSG_TYPE_REQ_RESP),
			.opcode = cpu_to_le32(opcode),
		},
		.property = cpu_to_le32(property),
		.value = cpu_to_le32(value),
	};
	int ret;

	scoped_guard(spinlock_irqsave, &otg->lock) {
		if (property == OPD_OTG_CID_STATUS || property == OPD_OTG_AP_ENABLE) {
			if (!opd_otg_can_redetect(otg, epoch))
				return -ENOTCONN;
		} else if (!otg->online ||
			   (value && (!otg->request || !otg->source_host ||
				      otg->epoch != otg->attempt_epoch))) {
			return -ENOTCONN;
		}
		reinit_completion(&otg->ack);
		otg->pending_opcode = opcode;
		otg->pending = property;
	}

	ret = pmic_glink_send(otg->client, &req, sizeof(req));
	if (!ret && !wait_for_completion_timeout(&otg->ack, msecs_to_jiffies(500)))
		ret = -ETIMEDOUT;

	guard(spinlock_irqsave)(&otg->lock);
	if (ret == -ETIMEDOUT)
		otg->timed_out = true;
	otg->pending = 0;
	return ret ?: otg->status;
}

static int opd_otg_set(struct opd_otg_state *otg, u32 property, u32 value)
{
	return opd_otg_transfer(otg, OPD_OTG_SET, property, value, 0);
}

static void opd_otg_maybe_redetect(struct opd_otg_state *otg)
{
	/* CID was still zero at 1.5 s, but read as one at 113 s.
	 * Keep early samples fast and bound the tail to 15 extra reads.
	 */
	static const unsigned int retry_ms[] = {
		500, 500, 500, 1000, 1000, 2000, 2000, 4000, 4000,
		8000, 16000, 20000, 20000, 20000, 16000,
	};
	unsigned long now, delay;
	u32 epoch;
	int ret;

	scoped_guard(spinlock_irqsave, &otg->lock) {
		if (!otg->redetect_pending)
			return;
		epoch = otg->epoch;
		if (!opd_otg_can_redetect(otg, epoch)) {
			otg->redetect_pending = false;
			return;
		}
		now = jiffies;
		if (time_before(now, otg->redetect_at)) {
			queue_delayed_work(system_percpu_wq, &otg->work,
					   otg->redetect_at - now);
			return;
		}
		otg->redetect_pending = false;
	}

	ret = opd_otg_transfer(otg, OPD_OTG_GET, OPD_OTG_CID_STATUS, 0, epoch);
	dev_info_ratelimited(otg->dev, "OPD2515 OTG: CID query result %d value %u\n",
			     ret, ret ? 0 : otg->reply_value);
	if (ret)
		return;

	if (otg->reply_value != 1) {
		guard(spinlock_irqsave)(&otg->lock);

		if (otg->reply_value || otg->cid_retries >= ARRAY_SIZE(retry_ms) ||
		    otg->redetect_pending || !opd_otg_can_redetect(otg, epoch))
			return;

		delay = msecs_to_jiffies(retry_ms[otg->cid_retries++]);
		otg->redetect_pending = true;
		otg->redetect_at = jiffies + delay;
		queue_delayed_work(system_percpu_wq, &otg->work, delay);
		return;
	}

	scoped_guard(spinlock_irqsave, &otg->lock) {
		if (!opd_otg_can_redetect(otg, epoch))
			return;
		otg->redetect_pending = false;
		otg->redetect_used = true;
	}
	ret = opd_otg_transfer(otg, OPD_OTG_SET, OPD_OTG_AP_ENABLE, 1, epoch);
	dev_info_ratelimited(otg->dev, "OPD2515 OTG: connector redetect result %d\n", ret);
}

static bool opd_otg_cool(struct opd_otg_state *otg)
{
	int left, right;

	return !iio_read_channel_processed(otg->left, &left) &&
	       !iio_read_channel_processed(otg->right, &right) &&
	       left >= OPD_OTG_MIN_UV && left <= OPD_OTG_MAX_UV &&
	       right >= OPD_OTG_MIN_UV && right <= OPD_OTG_MAX_UV;
}

static void opd_otg_off(struct opd_otg_state *otg)
{
	int ret;

	if (!otg->output_possible)
		return;

	otg->stopping = true;
	ret = opd2515_otg_trial == 1 ? 0 : opd_otg_set(otg, OPD_OTG_ENABLE, 0);
	/* SET replies do not identify the request value. A late enable reply
	 * cannot establish that a later disable request took effect.
	 */
	if (ret || otg->timed_out) {
		dev_warn_ratelimited(otg->dev, "OPD2515 OTG: off remains unverified (%d)\n", ret);
		return;
	}

	opd_otg_set_output_possible(otg, false);
	otg->stopping = false;
	dev_info(otg->dev, "OPD2515 OTG: %s off\n", opd2515_otg_trial == 1 ? "dry run" : "firmware acknowledged");
}

static void opd_otg_wait_for_host(struct opd_otg_state *otg)
{
	guard(spinlock_irqsave)(&otg->lock);

	if (!otg->online || !otg->request || !otg->source_host || otg->attempted)
		return;

	if (!otg->role_wait_started || otg->role_wait_epoch != otg->epoch) {
		otg->role_wait_started = true;
		otg->role_wait_epoch = otg->epoch;
		otg->role_wait_until = jiffies + msecs_to_jiffies(OPD_OTG_ROLE_TIMEOUT_MS);
	}
	if (time_before(jiffies, otg->role_wait_until)) {
		queue_delayed_work(system_percpu_wq, &otg->work,
				   msecs_to_jiffies(OPD_OTG_ROLE_POLL_MS));
		return;
	}

	/* A later connector or firmware event can check the role again. */
	dev_warn_ratelimited(otg->dev, "OPD2515 OTG: timed out waiting for the host role\n");
}

static void opd_otg_work(struct work_struct *work)
{
	struct opd_otg_state *otg = container_of(to_delayed_work(work), struct opd_otg_state, work);
	bool requested;
	bool host;
	int ret;

	/* Require a fresh attachment after a completed shutdown. */
	scoped_guard(spinlock_irqsave, &otg->lock) {
		if (!otg->output_possible && !otg->timed_out &&
		    otg->epoch != otg->attempt_epoch)
			otg->attempted = false;
	}

	opd_otg_maybe_redetect(otg);
	requested = opd_otg_requested(otg);
	host = requested && usb_role_switch_get_role(otg->role_switch) == USB_ROLE_HOST;
	if (otg->output_possible) {
		if (otg->stopping || !host || !opd_otg_cool(otg))
			opd_otg_off(otg);
	} else if (!otg->attempted && host) {
		scoped_guard(spinlock_irqsave, &otg->lock) {
			if (!otg->online || !otg->request || !otg->source_host)
				return;
			otg->attempted = true;
			otg->attempt_epoch = otg->epoch;
		}
		if (!opd_otg_cool(otg)) {
			dev_warn(otg->dev, "OPD2515 OTG: rejected by connector temperature check\n");
			return;
		}

		if (opd_otg_powered()) {
			ret = opd_otg_set(otg, OPD_OTG_CURRENT, OPD_OTG_TRIAL_MA);
			if (ret) {
				dev_warn(otg->dev, "OPD2515 OTG: current limit request failed: %d\n", ret);
				return;
			}
			if (!opd_otg_requested(otg) ||
			    usb_role_switch_get_role(otg->role_switch) != USB_ROLE_HOST ||
			    !opd_otg_cool(otg))
				return;
		}

		opd_otg_set_output_possible(otg, true);
		ret = opd2515_otg_trial == 1 ? 0 : opd_otg_set(otg, OPD_OTG_ENABLE, 1);
		if (ret || !opd_otg_requested(otg)) {
			dev_warn(otg->dev, "OPD2515 OTG: enabling aborted (%d)\n", ret);
			opd_otg_off(otg);
		} else {
			dev_info(otg->dev, "OPD2515 OTG: %s on\n",
				 opd2515_otg_trial == 1 ? "dry run" : "firmware acknowledged");
		}
	}

	if (otg->output_possible)
		queue_delayed_work(system_percpu_wq, &otg->work,
				   msecs_to_jiffies(OPD_OTG_POLL_MS));
	else if (requested)
		opd_otg_wait_for_host(otg);
}

static void opd_otg_put_role(void *data)
{
	usb_role_switch_put(data);
}

static struct opd_otg_state *opd_otg_init(struct device *dev, struct fwnode_handle *port)
{
	struct opd_otg_state *otg;
	int ret;

	if ((!opd_otg_powered() && opd2515_otg_trial != 1) ||
	    opd2515_otg_trial > 2 ||
	    !device_is_compatible(dev->parent, "oppo,opd2515-usb-pmic-glink") ||
	    !fwnode_property_present(port, "io-channels"))
		return NULL;

	otg = devm_kzalloc(dev, sizeof(*otg), GFP_KERNEL);
	if (!otg)
		return ERR_PTR(-ENOMEM);

	otg->dev = dev;
	otg->left = devm_fwnode_iio_channel_get_by_name(dev, port, "usb-temp-left");
	if (IS_ERR(otg->left))
		return ERR_CAST(otg->left);
	otg->right = devm_fwnode_iio_channel_get_by_name(dev, port, "usb-temp-right");
	if (IS_ERR(otg->right))
		return ERR_CAST(otg->right);

	otg->role_switch = fwnode_usb_role_switch_get(port);
	if (IS_ERR_OR_NULL(otg->role_switch))
		return ERR_PTR(otg->role_switch ? PTR_ERR(otg->role_switch) : -ENODEV);
	ret = devm_add_action_or_reset(dev, opd_otg_put_role, otg->role_switch);
	if (ret)
		return ERR_PTR(ret);

	spin_lock_init(&otg->lock);
	init_completion(&otg->ack);
	INIT_DELAYED_WORK(&otg->work, opd_otg_work);
	otg->client = devm_pmic_glink_client_alloc(dev, PMIC_GLINK_OWNER_BATTMGR,
						 opd_otg_message, opd_otg_service, otg);
	if (IS_ERR(otg->client))
		return ERR_CAST(otg->client);

	if (opd_otg_powered() &&
	    fwnode_property_present(port, "oppo,usb-otg-suspend")) {
		sysfs_attr_init(&otg->output_attr.attr);
		otg->output_attr.attr.name = "otg_output_possible";
		otg->output_attr.attr.mode = 0444;
		otg->output_attr.show = otg_output_possible_show;
		otg->output_attrs[0] = &otg->output_attr.attr;
		otg->output_group.attrs = otg->output_attrs;
		ret = devm_device_add_group(dev, &otg->output_group);
		if (ret)
			dev_warn(dev, "OPD2515 OTG: cannot report output state (%d)\n", ret);
		else
			otg->report_output = true;
	}

	return otg;
}

static void opd_otg_resume(struct opd_otg_state *otg)
{
	if (!otg)
		return;

	enable_delayed_work(&otg->work);
	mod_delayed_work(system_percpu_wq, &otg->work, 0);
}

static int opd_otg_suspend(struct opd_otg_state *otg)
{
	bool busy;

	if (!otg)
		return 0;

	disable_delayed_work_sync(&otg->work);
	scoped_guard(spinlock_irqsave, &otg->lock) {
		busy = otg->output_possible || (otg->request && otg->source_host);
		if (!busy) {
			otg->redetect_pending = false;
			otg->request = false;
			otg->source_host = false;
			otg->epoch++;
		}
	}

	if (busy) {
		opd_otg_resume(otg);
		dev_info(otg->dev, "OPD2515 OTG: suspend blocked while host power is in use\n");
		return -EBUSY;
	}

	return 0;
}

static void opd_otg_stop(struct opd_otg_state *otg)
{
	if (!otg)
		return;
	disable_delayed_work_sync(&otg->work);
	opd_otg_off(otg);
}

MODULE_IMPORT_NS("IIO_CONSUMER");
