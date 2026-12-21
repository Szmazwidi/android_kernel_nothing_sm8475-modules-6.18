/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _RMNET_PS_IDLE_H
#define _RMNET_PS_IDLE_H

#include <linux/types.h>

bool rmnet_ps_sample_interrupted(void);
void rmnet_ps_hint_init(void);
void rmnet_ps_hint_exit(void);

#endif
