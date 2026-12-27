/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_OPD2515_ICC_BOOT_H
#define _LINUX_OPD2515_ICC_BOOT_H

#ifdef CONFIG_OPD2515_ICC_BOOT_QUIRKS
#include <linux/sched.h>

/* The initial ICC vote can still own a pending RPMh request on timeout. */
extern struct task_struct *opd2515_icc_boot_task;
#endif

#endif
