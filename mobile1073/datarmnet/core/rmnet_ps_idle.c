// SPDX-License-Identifier: GPL-2.0-only
#include <linux/atomic.h>
#include <linux/string.h>
#include <trace/events/power.h>
#include "qmi_rmnet.h"
#include "rmnet_ps_idle.h"

/*
 * The first DFC request can race filesystem sync, before PM notifiers
 * or freezable queues run. Invalidate one idle sample. Early aborts
 * need not emit a matching end event. Never touch port or work state
 * from the callback. This is a hint, not a barrier against suspend.
 */
static atomic_t rmnet_ps_interrupted = ATOMIC_INIT(0);
static bool rmnet_ps_hint_registered;

static void rmnet_ps_suspend_hint(void *data, const char *action,
				  int val, bool start)
{
	if (!start)
		return;

	if (!strcmp(action, "suspend_enter") || !strcmp(action, "freeze_processes"))
		atomic_set(&rmnet_ps_interrupted, 1);
	else if (!strcmp(action, "thaw_processes"))
		atomic_set(&rmnet_ps_interrupted, 0);
}

bool rmnet_ps_sample_interrupted(void)
{
	return atomic_xchg(&rmnet_ps_interrupted, 0);
}

void rmnet_ps_hint_init(void)
{
	if (IS_ENABLED(CONFIG_QTI_QMI_POWER_COLLAPSE) &&
	    IS_ENABLED(CONFIG_SUSPEND)) {
		if (register_trace_suspend_resume(rmnet_ps_suspend_hint, NULL))
			pr_warn("rmnet: suspend hint unavailable\n");
		else
			rmnet_ps_hint_registered = true;
	}
}

void rmnet_ps_hint_exit(void)
{
	if (rmnet_ps_hint_registered) {
		unregister_trace_suspend_resume(rmnet_ps_suspend_hint, NULL);
		tracepoint_synchronize_unregister();
	}
}
