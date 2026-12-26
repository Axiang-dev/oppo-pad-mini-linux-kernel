/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_OPD2515_ICC_TRACE_H
#define _LINUX_OPD2515_ICC_TRACE_H

#ifdef CONFIG_OPD2515_ICC_BOOT_QUIRKS
#include <linux/sched.h>

extern struct task_struct *opd2515_icc_trace_task;
#endif

#if defined(CONFIG_OPD2515_ICC_BOOT_QUIRKS) && defined(CONFIG_OPD2515_VISUAL_ENTRY)
extern __printf(1, 2) void opd2515_visual_log(const char *fmt, ...);

/* Scope synchronous commit and RPMh checkpoints to the triggering task. */
#define OPD_COMMIT_LOG(...) do { \
	if (READ_ONCE(opd2515_icc_trace_task) == current) \
		opd2515_visual_log(__VA_ARGS__); \
} while (0)
#else
#define OPD_COMMIT_LOG(...) do { } while (0)
#endif

#endif
