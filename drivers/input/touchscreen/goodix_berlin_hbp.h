/* SPDX-License-Identifier: GPL-2.0-or-later */
/* OPD2515 diagnostic interface for the stock GT9966 HBP firmware. */
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#define GOODIX_HBP_FRAME_ADDR	0x1036c
#define GOODIX_HBP_FRAME_SIZE	3726
#define GOODIX_HBP_HEADER_SIZE	16

struct goodix_hbp {
	struct miscdevice misc;
	struct kref ref;
	struct mutex lock;
	wait_queue_head_t wait;
	atomic_t readers;
	u32 generation;
	bool dead;
	bool have_frame;
	u8 frame[GOODIX_HBP_FRAME_SIZE];
	u8 scratch[GOODIX_HBP_FRAME_SIZE];
};

struct goodix_hbp_reader {
	struct goodix_hbp *hbp;
	struct mutex lock;
	u32 generation;
	u8 frame[GOODIX_HBP_FRAME_SIZE];
};

static void goodix_hbp_free(struct kref *ref)
{
	kfree(container_of(ref, struct goodix_hbp, ref));
}

static int goodix_hbp_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	struct goodix_hbp *hbp = container_of(misc, struct goodix_hbp, misc);
	struct goodix_hbp_reader *reader;

	reader = kzalloc(sizeof(*reader), GFP_KERNEL);
	if (!reader)
		return -ENOMEM;

	kref_get(&hbp->ref);
	mutex_init(&reader->lock);
	reader->hbp = hbp;
	reader->generation = READ_ONCE(hbp->generation);
	file->private_data = reader;
	atomic_inc(&hbp->readers);
	return stream_open(inode, file);
}

static int goodix_hbp_release(struct inode *inode, struct file *file)
{
	struct goodix_hbp_reader *reader = file->private_data;
	struct goodix_hbp *hbp = reader->hbp;

	atomic_dec(&hbp->readers);
	kref_put(&hbp->ref, goodix_hbp_free);
	kfree(reader);
	return 0;
}

static bool goodix_hbp_readable(struct goodix_hbp_reader *reader)
{
	return READ_ONCE(reader->hbp->generation) != READ_ONCE(reader->generation);
}

static ssize_t goodix_hbp_read(struct file *file, char __user *buf,
			       size_t count, loff_t *offset)
{
	struct goodix_hbp_reader *reader = file->private_data;
	struct goodix_hbp *hbp = reader->hbp;
	u32 generation;
	ssize_t ret;

	if (!count)
		return 0;
	if (count < GOODIX_HBP_FRAME_SIZE)
		return -EMSGSIZE;

	ret = mutex_lock_interruptible(&reader->lock);
	if (ret)
		return ret;
	if (!(file->f_flags & O_NONBLOCK)) {
		ret = wait_event_interruptible(hbp->wait,
				READ_ONCE(hbp->dead) || goodix_hbp_readable(reader));
		if (ret)
			goto out_unlock;
	}

	mutex_lock(&hbp->lock);
	if (hbp->dead) {
		ret = -ENODEV;
	} else if (!goodix_hbp_readable(reader)) {
		ret = -EAGAIN;
	} else {
		generation = hbp->generation;
		memcpy(reader->frame, hbp->frame, GOODIX_HBP_FRAME_SIZE);
		ret = GOODIX_HBP_FRAME_SIZE;
	}
	mutex_unlock(&hbp->lock);

	if (ret > 0) {
		if (copy_to_user(buf, reader->frame, ret))
			ret = -EFAULT;
		else
			WRITE_ONCE(reader->generation, generation);
	}

out_unlock:
	mutex_unlock(&reader->lock);
	return ret;
}

static __poll_t goodix_hbp_poll(struct file *file, poll_table *wait)
{
	struct goodix_hbp_reader *reader = file->private_data;
	struct goodix_hbp *hbp = reader->hbp;

	poll_wait(file, &hbp->wait, wait);
	if (READ_ONCE(hbp->dead))
		return EPOLLHUP | EPOLLERR;
	return goodix_hbp_readable(reader) ? EPOLLIN | EPOLLRDNORM : 0;
}

static const struct file_operations goodix_hbp_fops = {
	.owner = THIS_MODULE,
	.open = goodix_hbp_open,
	.release = goodix_hbp_release,
	.read = goodix_hbp_read,
	.poll = goodix_hbp_poll,
};

static void goodix_hbp_capture(struct goodix_hbp *hbp, struct regmap *regmap)
{
	u8 *frame = hbp->scratch;
	unsigned int sum = 0;
	int i;

	if (!atomic_read(&hbp->readers))
		return;
	if (regmap_raw_read(regmap, GOODIX_HBP_FRAME_ADDR, frame, GOODIX_HBP_FRAME_SIZE))
		return;
	if (frame[0] != 0x80 || get_unaligned_le16(frame + 6) != GOODIX_HBP_FRAME_SIZE)
		return;
	for (i = 0; i < 12; i++)
		sum += frame[i];
	if (sum != get_unaligned_le16(frame + 12))
		return;

	mutex_lock(&hbp->lock);
	if (hbp->have_frame && !memcmp(hbp->frame + 4, frame + 4, 2)) {
		mutex_unlock(&hbp->lock);
		return;
	}
	memcpy(hbp->frame, frame, GOODIX_HBP_FRAME_SIZE);
	hbp->have_frame = true;
	WRITE_ONCE(hbp->generation, hbp->generation + 1);
	mutex_unlock(&hbp->lock);
	wake_up_interruptible(&hbp->wait);
}

static void goodix_hbp_remove(void *data)
{
	struct goodix_hbp *hbp = data;

	misc_deregister(&hbp->misc);
	mutex_lock(&hbp->lock);
	WRITE_ONCE(hbp->dead, true);
	mutex_unlock(&hbp->lock);
	wake_up_interruptible(&hbp->wait);
	kref_put(&hbp->ref, goodix_hbp_free);
}

static struct goodix_hbp *goodix_hbp_register(struct device *dev)
{
	struct goodix_hbp *hbp;
	int ret;

	hbp = kzalloc(sizeof(*hbp), GFP_KERNEL);
	if (!hbp)
		return ERR_PTR(-ENOMEM);

	kref_init(&hbp->ref);
	mutex_init(&hbp->lock);
	init_waitqueue_head(&hbp->wait);
	atomic_set(&hbp->readers, 0);
	hbp->misc.minor = MISC_DYNAMIC_MINOR;
	hbp->misc.name = "goodix-hbp";
	hbp->misc.fops = &goodix_hbp_fops;
	hbp->misc.parent = dev;
	hbp->misc.mode = 0600;

	ret = misc_register(&hbp->misc);
	if (ret) {
		kref_put(&hbp->ref, goodix_hbp_free);
		return ERR_PTR(ret);
	}

	/* The threaded IRQ is registered later and is released first. */
	ret = devm_add_action_or_reset(dev, goodix_hbp_remove, hbp);
	return ret ? ERR_PTR(ret) : hbp;
}
