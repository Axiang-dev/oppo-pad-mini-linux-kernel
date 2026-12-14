/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_OPD2515_PERSIST_LOG_H
#define _LINUX_OPD2515_PERSIST_LOG_H

void opd2515_persist_log(const char *fmt, ...);
void opd2515_persist_initcall_start(unsigned int level,
				      unsigned int index, void *fn);
void opd2515_persist_initcall_end(unsigned int level,
				    unsigned int index, void *fn, int ret);
void opd2515_persist_flush(void);

#endif /* _LINUX_OPD2515_PERSIST_LOG_H */
