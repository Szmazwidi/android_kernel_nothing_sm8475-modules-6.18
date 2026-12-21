// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2020, The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/rcupdate.h>
#include <linux/string.h>
#include <linux/skbuff.h>
#include <linux/workqueue.h>
#include "ipa.h"
#include <uapi/linux/msm_rmnet.h>
#include "ipa_i.h"

enum ipa_rmnet_ctl_state {
	IPA_RMNET_CTL_NOT_REG,
	IPA_RMNET_CTL_REGD, /* rmnet_ctl register */
	IPA_RMNET_CTL_PIPE_READY, /* sys pipe setup */
	IPA_RMNET_CTL_START, /* rmnet_ctl register + pipe setup */
};

#define IPA_RMNET_CTL_PIPE_NOT_READY (0)
#define IPA_RMNET_CTL_PIPE_TX_READY (1 << 0)
#define IPA_RMNET_CTL_PIPE_RX_READY (1 << 1)
#define IPA_RMNET_CTL_PIPE_READY_ALL (IPA_RMNET_CTL_PIPE_TX_READY | \
	IPA_RMNET_CTL_PIPE_RX_READY) /* TX Ready + RX ready */


#define IPA_WWAN_CONS_DESC_FIFO_SZ 256
#define RMNET_CTRL_QUEUE_MAX (2 * IPA_WWAN_CONS_DESC_FIFO_SZ)
#define RMNET_CTRL_HEAD_RETRIES 3

struct ipa3_rmnet_ctl_cb_info {
	ipa_rmnet_ctl_ready_cb ready_cb;
	ipa_rmnet_ctl_stop_cb stop_cb;
	ipa_rmnet_ctl_rx_notify_cb rx_notify_cb;
	void *ready_cb_user_data;
	void *stop_cb_user_data;
	void *rx_notify_cb_user_data;
};

struct ipa3_rmnet_ctl_stats {
	atomic_t outstanding_pkts;
	u32 tx_pkt_sent;
	u32 rx_pkt_rcvd;
	u64 tx_byte_sent;
	u64 rx_byte_rcvd;
	u32 tx_pkt_dropped;
	u32 rx_pkt_dropped;
	u64 tx_byte_dropped;
	u64 rx_byte_dropped;
};

struct rmnet_ctl_ipa3_context {
	struct ipa3_rmnet_ctl_stats stats;
	enum ipa_rmnet_ctl_state state;
	u8 pipe_state;
	struct ipa_sys_connect_params apps_to_ipa_low_lat_ep_cfg;
	struct ipa_sys_connect_params ipa_to_apps_low_lat_ep_cfg;
	u32 apps_to_ipa3_low_lat_hdl;
	u32 ipa3_to_apps_low_lat_hdl;
	spinlock_t tx_lock;
	struct ipa3_rmnet_ctl_cb_info cb_info;
	struct sk_buff_head tx_queue;
	u32 rmnet_ctl_pm_hdl;
	u64 pm_generation; /* protected by tx_lock */
	unsigned int head_retries;
	bool worker_sending;
	unsigned int submitting; /* TX call or worker holding a PM vote */
	bool pm_registered; /* lifecycle mutex */
	bool teardown_pending; /* never publish a partially torn-down pair */
	struct mutex lock;
	struct workqueue_struct *wq;
};

static struct rmnet_ctl_ipa3_context *rmnet_ctl_ipa3_ctx;

static void rmnet_ctl_wakeup_ipa(struct work_struct *work);
static DECLARE_DELAYED_WORK(rmnet_ctl_wakeup_work,
	rmnet_ctl_wakeup_ipa);
static void apps_rmnet_ctl_tx_complete_notify(void *priv,
	enum ipa_dp_evt_type evt, unsigned long data);
static void apps_rmnet_ctl_receive_notify(void *priv,
	enum ipa_dp_evt_type evt, unsigned long data);
static int ipa3_rmnet_ctl_register_pm_client(void);
static void ipa3_rmnet_ctl_deregister_pm_client(void);

/* ctx->lock serializes the lifetime of the PM handle. An accepted skb
 * can complete after unregister. Do not retire its handle or reuse the
 * numeric id for an unrelated client until the last completion.
 */
static void rmnet_ctl_retire_idle(struct rmnet_ctl_ipa3_context *ctx)
{
	unsigned long flags;
	bool busy;

	if (!ctx->pm_registered || ctx->state == IPA_RMNET_CTL_START ||
	    ctx->state == IPA_RMNET_CTL_REGD)
		return;
	spin_lock_irqsave(&ctx->tx_lock, flags);
	busy = ctx->submitting || atomic_read(&ctx->stats.outstanding_pkts);
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
	if (!busy)
		ipa3_rmnet_ctl_deregister_pm_client();
}

static void rmnet_ctl_retire_work_fn(struct work_struct *work)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;

	mutex_lock(&ctx->lock);
	rmnet_ctl_retire_idle(ctx);
	mutex_unlock(&ctx->lock);
}
static DECLARE_WORK(rmnet_ctl_retire_work, rmnet_ctl_retire_work_fn);

/* Called under tx_lock. Keep the vote across inline completions. */
static void rmnet_ctl_tx_idle(struct rmnet_ctl_ipa3_context *ctx)
{
	if (ctx->submitting || atomic_read(&ctx->stats.outstanding_pkts))
		return;
	if (ctx->state == IPA_RMNET_CTL_START || ctx->state == IPA_RMNET_CTL_REGD)
		ipa_pm_deferred_deactivate(ctx->rmnet_ctl_pm_hdl);
	else
		queue_work(ctx->wq, &rmnet_ctl_retire_work);
}

int ipa3_rmnet_ctl_init(void)
{
	char buff[IPA_RESOURCE_NAME_MAX];

	if (!ipa3_ctx) {
		IPAERR("ipa3_ctx was not initialized\n");
		return -EINVAL;
	}

	if (ipa_get_ep_mapping(IPA_CLIENT_APPS_WAN_LOW_LAT_PROD) == -1 ||
		ipa_get_ep_mapping(IPA_CLIENT_APPS_WAN_LOW_LAT_CONS) == -1)
	{
		IPAERR("invalid low lat endpoints\n");
		return -EINVAL;
	}

	rmnet_ctl_ipa3_ctx = kzalloc(sizeof(*rmnet_ctl_ipa3_ctx),
			GFP_KERNEL);

	if (!rmnet_ctl_ipa3_ctx)
		return -ENOMEM;

	snprintf(buff, IPA_RESOURCE_NAME_MAX, "rmnet_ctlwq");
	rmnet_ctl_ipa3_ctx->wq = alloc_workqueue(buff,
		WQ_MEM_RECLAIM | WQ_UNBOUND | WQ_SYSFS, 1);
	if (!rmnet_ctl_ipa3_ctx->wq) {
		kfree(rmnet_ctl_ipa3_ctx);
		rmnet_ctl_ipa3_ctx = NULL;
		return -ENOMEM;
	}
	memset(&rmnet_ctl_ipa3_ctx->apps_to_ipa_low_lat_ep_cfg, 0,
		sizeof(struct ipa_sys_connect_params));
	memset(&rmnet_ctl_ipa3_ctx->ipa_to_apps_low_lat_ep_cfg, 0,
		sizeof(struct ipa_sys_connect_params));
	skb_queue_head_init(&rmnet_ctl_ipa3_ctx->tx_queue);
	rmnet_ctl_ipa3_ctx->state = IPA_RMNET_CTL_NOT_REG;
	mutex_init(&rmnet_ctl_ipa3_ctx->lock);
	spin_lock_init(&rmnet_ctl_ipa3_ctx->tx_lock);
	rmnet_ctl_ipa3_ctx->pipe_state = IPA_RMNET_CTL_PIPE_NOT_READY;
	return 0;
}

int ipa_register_rmnet_ctl_cb(
	void (*ipa_rmnet_ctl_ready_cb)(void *user_data1),
	void *user_data1,
	void (*ipa_rmnet_ctl_stop_cb)(void *user_data2),
	void *user_data2,
	void (*ipa_rmnet_ctl_rx_notify_cb)(
	void *user_data3, void *rx_data),
	void *user_data3)
{
	unsigned long flags;
	int ret;

	/* check ipa3_ctx existed or not */
	if (!ipa3_ctx) {
		IPADBG("rmnet_ctl_ctx haven't initialized\n");
		return -EAGAIN;
	}

	if (!ipa3_ctx->rmnet_ctl_enable) {
		IPAERR("low lat pipes are not supported");
		return -ENXIO;
	}

	if (!rmnet_ctl_ipa3_ctx) {
		IPADBG("rmnet_ctl_ctx haven't initialized\n");
		return -EAGAIN;
	}

	mutex_lock(&rmnet_ctl_ipa3_ctx->lock);
	if (rmnet_ctl_ipa3_ctx->state != IPA_RMNET_CTL_NOT_REG &&
		rmnet_ctl_ipa3_ctx->state != IPA_RMNET_CTL_PIPE_READY) {
		IPADBG("rmnet_ctl registered already\n");
		mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
		return -EEXIST;
	}
	/* Do not publish callbacks or START without a valid PM vote handle. */
	ret = rmnet_ctl_ipa3_ctx->pm_registered ? 0 : ipa3_rmnet_ctl_register_pm_client();
	if (ret) {
		mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
		return ret;
	}
	spin_lock_irqsave(&rmnet_ctl_ipa3_ctx->tx_lock, flags);
	rmnet_ctl_ipa3_ctx->cb_info.ready_cb = ipa_rmnet_ctl_ready_cb;
	rmnet_ctl_ipa3_ctx->cb_info.ready_cb_user_data = user_data1;
	rmnet_ctl_ipa3_ctx->cb_info.stop_cb = ipa_rmnet_ctl_stop_cb;
	rmnet_ctl_ipa3_ctx->cb_info.stop_cb_user_data = user_data2;
	rmnet_ctl_ipa3_ctx->cb_info.rx_notify_cb = ipa_rmnet_ctl_rx_notify_cb;
	rmnet_ctl_ipa3_ctx->cb_info.rx_notify_cb_user_data = user_data3;
	if (rmnet_ctl_ipa3_ctx->state == IPA_RMNET_CTL_NOT_REG)
		rmnet_ctl_ipa3_ctx->state = IPA_RMNET_CTL_REGD;
	else
		rmnet_ctl_ipa3_ctx->state = IPA_RMNET_CTL_START;
	spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock, flags);
	if (rmnet_ctl_ipa3_ctx->state == IPA_RMNET_CTL_START && ipa_rmnet_ctl_ready_cb)
		ipa_rmnet_ctl_ready_cb(user_data1);
	mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
	IPADBG("rmnet_ctl registered successfually\n");
	return 0;
}
EXPORT_SYMBOL(ipa_register_rmnet_ctl_cb);

/* Caller holds lock, has stopped TX under tx_lock and cannot reopen
 * the channel before the worker and its queue have drained.
 */
static void rmnet_ctl_drain_tx(void)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	struct sk_buff *skb;
	unsigned long flags;

	cancel_delayed_work_sync(&rmnet_ctl_wakeup_work);
	spin_lock_irqsave(&ctx->tx_lock, flags);
	ctx->head_retries = 0;
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
	while ((skb = skb_dequeue(&ctx->tx_queue))) {
		spin_lock_irqsave(&ctx->tx_lock, flags);
		ctx->stats.tx_pkt_dropped++;
		ctx->stats.tx_byte_dropped += skb->len;
		spin_unlock_irqrestore(&ctx->tx_lock, flags);
		kfree_skb(skb);
	}
}

int ipa_unregister_rmnet_ctl_cb(void)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	bool started;
	unsigned long flags;

	/* check ipa3_ctx existed or not */
	if (!ipa3_ctx) {
		IPADBG("IPA driver haven't initialized\n");
		return -EAGAIN;
	}

	if (!ipa3_ctx->rmnet_ctl_enable) {
		IPAERR("low lat pipe is disabled");
		return -ENXIO;
	}

	if (!rmnet_ctl_ipa3_ctx) {
		IPADBG("rmnet_ctl_ctx haven't initialized\n");
		return -EAGAIN;
	}

	mutex_lock(&rmnet_ctl_ipa3_ctx->lock);
	if (rmnet_ctl_ipa3_ctx->state != IPA_RMNET_CTL_REGD &&
		rmnet_ctl_ipa3_ctx->state != IPA_RMNET_CTL_START) {
		IPADBG("rmnet_ctl unregistered already\n");
		mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
		return 0;
	}
	spin_lock_irqsave(&ctx->tx_lock, flags);
	started = ctx->state == IPA_RMNET_CTL_START;
	ctx->pm_generation++;
	ctx->state = started ? IPA_RMNET_CTL_PIPE_READY : IPA_RMNET_CTL_NOT_REG;
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
	if (started && ctx->cb_info.stop_cb)
		ctx->cb_info.stop_cb(ctx->cb_info.stop_cb_user_data);
	/* Wait for the old endpoint and any RX callback already dispatched. */
	synchronize_rcu();
	memset(&ctx->cb_info, 0, sizeof(ctx->cb_info));
	rmnet_ctl_drain_tx();
	rmnet_ctl_retire_idle(ctx);
	mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);

	IPADBG("rmnet_ctl unregistered successfually\n");
	return 0;
}
EXPORT_SYMBOL(ipa_unregister_rmnet_ctl_cb);

/* The two halves may arrive in either order. Publish START only when
 * both sys pipes have completed setup. The caller holds ctx->lock.
 */
static int rmnet_ctl_can_setup(struct rmnet_ctl_ipa3_context *ctx, u8 bit)
{
	if (ctx->teardown_pending)
		return -EBUSY;
	return ctx->pipe_state & bit ? -EEXIST : 0;
}

static void rmnet_ctl_pipe_ready(struct rmnet_ctl_ipa3_context *ctx, u8 bit)
{
	unsigned long flags;

	ctx->pipe_state |= bit;
	if (ctx->pipe_state != IPA_RMNET_CTL_PIPE_READY_ALL)
		return;
	spin_lock_irqsave(&ctx->tx_lock, flags);
	ctx->state = ctx->state == IPA_RMNET_CTL_REGD ?
		IPA_RMNET_CTL_START : IPA_RMNET_CTL_PIPE_READY;
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
	if (ctx->state == IPA_RMNET_CTL_START && ctx->cb_info.ready_cb)
		ctx->cb_info.ready_cb(ctx->cb_info.ready_cb_user_data);
}

int ipa3_setup_apps_low_lat_cons_pipe(bool rmnet_config,
	struct rmnet_ingress_param *ingress_param)
{
	struct ipa_sys_connect_params *ipa_low_lat_ep_cfg;
	int ret = 0;
	int ep_idx;

	if (!ipa3_ctx->rmnet_ctl_enable) {
		IPAERR("low lat pipe is disabled");
		return 0;
	}
	ep_idx = ipa_get_ep_mapping(
		IPA_CLIENT_APPS_WAN_LOW_LAT_CONS);
	if (ep_idx == IPA_EP_NOT_ALLOCATED) {
		IPADBG("Low lat datapath not supported\n");
		return -ENXIO;
	}
	mutex_lock(&rmnet_ctl_ipa3_ctx->lock);
	ret = rmnet_ctl_can_setup(rmnet_ctl_ipa3_ctx, IPA_RMNET_CTL_PIPE_RX_READY);
	if (ret) {
		mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
		return ret;
	}
	ipa_low_lat_ep_cfg =
		&rmnet_ctl_ipa3_ctx->ipa_to_apps_low_lat_ep_cfg;
	/*
	 * Removing bypass aggr from assign_policy
	 * and placing it here for future enablement
	 */
	ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_en = IPA_BYPASS_AGGR;
	if (rmnet_config && ingress_param) {
		/* Open for future cs offload disablement on low lat pipe */
		if (ingress_param->cs_offload_en) {
			ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
				IPA_ENABLE_CS_DL_QMAP;
		} else {
			ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
				IPA_DISABLE_CS_OFFLOAD;
		}
		ipa_low_lat_ep_cfg->ext_ioctl_v2 = true;
		ipa_low_lat_ep_cfg->int_modt = ingress_param->int_modt;
		ipa_low_lat_ep_cfg->int_modc = ingress_param->int_modc;
		ipa_low_lat_ep_cfg->buff_size = ingress_param->buff_size;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_byte_limit =
			ingress_param->agg_byte_limit;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_pkt_limit =
			ingress_param->agg_pkt_limit;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_time_limit =
			ingress_param->agg_time_limit;
	} else {
		ipa_low_lat_ep_cfg->ext_ioctl_v2 = false;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
			IPA_ENABLE_CS_DL_QMAP;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_byte_limit =
			0;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_pkt_limit =
			0;
	}

	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_len = 8;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata_valid
		= 1;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata
		= 1;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_pkt_size_valid
		= 1;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_pkt_size
		= 2;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr_ext.hdr_total_len_or_pad_valid
		= true;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr_ext.hdr_total_len_or_pad
		= 0;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr_ext.hdr_payload_len_inc_padding
		= true;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr_ext.hdr_total_len_or_pad_offset
		= 0;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr_ext.hdr_little_endian
		= 0;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.metadata_mask.metadata_mask
		= 0xFF000000;
	ipa_low_lat_ep_cfg->client = IPA_CLIENT_APPS_WAN_LOW_LAT_CONS;
	ipa_low_lat_ep_cfg->notify = apps_rmnet_ctl_receive_notify;
	ipa_low_lat_ep_cfg->priv = NULL;
	ipa_low_lat_ep_cfg->desc_fifo_sz =
		IPA_WWAN_CONS_DESC_FIFO_SZ * IPA_FIFO_ELEMENT_SIZE;
	ret = ipa_setup_sys_pipe(
		&rmnet_ctl_ipa3_ctx->ipa_to_apps_low_lat_ep_cfg,
		&rmnet_ctl_ipa3_ctx->ipa3_to_apps_low_lat_hdl);
	if (!ret)
		rmnet_ctl_pipe_ready(rmnet_ctl_ipa3_ctx, IPA_RMNET_CTL_PIPE_RX_READY);
	mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
	return ret;
}

int ipa3_setup_apps_low_lat_prod_pipe(bool rmnet_config,
	struct rmnet_egress_param *egress_param)
{
	struct ipa_sys_connect_params *ipa_low_lat_ep_cfg;
	int ret = 0;
	int ep_idx;

	if (!ipa3_ctx->rmnet_ctl_enable) {
		IPAERR("Low lat pipe is disabled");
		return 0;
	}
	ep_idx = ipa_get_ep_mapping(
		IPA_CLIENT_APPS_WAN_LOW_LAT_PROD);
	if (ep_idx == IPA_EP_NOT_ALLOCATED) {
		IPAERR("low lat pipe not supported\n");
		return -EFAULT;
	}
	mutex_lock(&rmnet_ctl_ipa3_ctx->lock);
	ret = rmnet_ctl_can_setup(rmnet_ctl_ipa3_ctx, IPA_RMNET_CTL_PIPE_TX_READY);
	if (ret) {
		mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
		return ret;
	}
	ipa_low_lat_ep_cfg =
		&rmnet_ctl_ipa3_ctx->apps_to_ipa_low_lat_ep_cfg;
	if (rmnet_config && egress_param) {
		/* Open for future cs offload disablement on low lat pipe */
		IPAERR("Configuring low lat prod with rmnet config\n");
		ipa_low_lat_ep_cfg->ext_ioctl_v2 = true;
		ipa_low_lat_ep_cfg->int_modt = egress_param->int_modt;
		ipa_low_lat_ep_cfg->int_modc = egress_param->int_modc;
		if (egress_param->cs_offload_en) {
			ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_len = 8;
			ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
				IPA_ENABLE_CS_OFFLOAD_UL;
			ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_metadata_hdr_offset
				= 1;
			ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata_valid
				= 1;
			/* modem want offset at 0! */
			ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata = 0;
		} else {
			ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
				IPA_DISABLE_CS_OFFLOAD;
		}

		/* Open for future deaggr enablement on low lat pipe */
		if (!egress_param->aggr_en) {
			ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_en =
				IPA_BYPASS_AGGR;
		}
	} else {
		IPAERR("Configuring low lat prod without rmnet config\n");
		ipa_low_lat_ep_cfg->ext_ioctl_v2 = false;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_len = 8;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_offload_en =
			IPA_ENABLE_CS_OFFLOAD_UL;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.aggr.aggr_en =
			IPA_BYPASS_AGGR;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.cfg.cs_metadata_hdr_offset
			= 1;
		ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata_valid
			= 1;
		/* modem want offset at 0! */
		ipa_low_lat_ep_cfg->ipa_ep_cfg.hdr.hdr_ofst_metadata = 0;
	}
	ipa_low_lat_ep_cfg->ipa_ep_cfg.mode.dst =
		IPA_CLIENT_Q6_WAN_CONS;
	ipa_low_lat_ep_cfg->ipa_ep_cfg.mode.mode =
		IPA_DMA;
	ipa_low_lat_ep_cfg->client =
		IPA_CLIENT_APPS_WAN_LOW_LAT_PROD;
	ipa_low_lat_ep_cfg->notify =
		apps_rmnet_ctl_tx_complete_notify;
	ipa_low_lat_ep_cfg->desc_fifo_sz =
		IPA_SYS_TX_DATA_DESC_FIFO_SZ_8K;
	ipa_low_lat_ep_cfg->priv = NULL;

	ret = ipa_setup_sys_pipe(ipa_low_lat_ep_cfg,
		&rmnet_ctl_ipa3_ctx->apps_to_ipa3_low_lat_hdl);
	if (!ret)
		rmnet_ctl_pipe_ready(rmnet_ctl_ipa3_ctx, IPA_RMNET_CTL_PIPE_TX_READY);
	mutex_unlock(&rmnet_ctl_ipa3_ctx->lock);
	return ret;
}

int ipa3_teardown_apps_low_lat_pipes(void)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	unsigned long flags;
	int ret = 0;

	mutex_lock(&ctx->lock);
	if (ctx->state != IPA_RMNET_CTL_PIPE_READY &&
	    ctx->state != IPA_RMNET_CTL_START &&
	    ctx->pipe_state == IPA_RMNET_CTL_PIPE_NOT_READY) {
		mutex_unlock(&ctx->lock);
		return -EFAULT;
	}

	/* PIPE_READY is a channel state, not the RX-only pipe mask. */
	if (ctx->state == IPA_RMNET_CTL_PIPE_READY ||
	    ctx->state == IPA_RMNET_CTL_START) {
		spin_lock_irqsave(&ctx->tx_lock, flags);
		if (ctx->state == IPA_RMNET_CTL_PIPE_READY)
			ctx->state = IPA_RMNET_CTL_NOT_REG;
		else
			ctx->state = IPA_RMNET_CTL_REGD;
		ctx->pm_generation++;
		spin_unlock_irqrestore(&ctx->tx_lock, flags);
		if (ctx->state == IPA_RMNET_CTL_REGD && ctx->cb_info.stop_cb)
			ctx->cb_info.stop_cb(ctx->cb_info.stop_cb_user_data);
		/* Direct senders run under RCU. The worker is drained separately. */
		synchronize_rcu();
		rmnet_ctl_drain_tx();
		if (ctx->state == IPA_RMNET_CTL_REGD &&
		    !atomic_read(&ctx->stats.outstanding_pkts))
			ipa_pm_deferred_deactivate(ctx->rmnet_ctl_pm_hdl);
	}
	/* Serialize hardware teardown with setup. Retain each failed half
	 * for a retry, but attempt to stop the other half independently.
	 */
	if (ctx->pipe_state & IPA_RMNET_CTL_PIPE_RX_READY) {
		ret = ipa_teardown_sys_pipe(ctx->ipa3_to_apps_low_lat_hdl);
		if (!ret) {
			ctx->ipa3_to_apps_low_lat_hdl = -1;
			ctx->pipe_state &= ~IPA_RMNET_CTL_PIPE_RX_READY;
		} else {
			IPAERR("Failed to teardown IPA->APPS low lat pipe: %d\n", ret);
		}
	}
	if (ctx->pipe_state & IPA_RMNET_CTL_PIPE_TX_READY) {
		int rc = ipa_teardown_sys_pipe(ctx->apps_to_ipa3_low_lat_hdl);

		if (!rc) {
			ctx->apps_to_ipa3_low_lat_hdl = -1;
			ctx->pipe_state &= ~IPA_RMNET_CTL_PIPE_TX_READY;
		} else {
			IPAERR("Failed to teardown APPS->IPA low lat pipe: %d\n", rc);
			if (!ret)
				ret = rc;
		}
	}
	ctx->teardown_pending = ctx->pipe_state != IPA_RMNET_CTL_PIPE_NOT_READY;
	mutex_unlock(&ctx->lock);
	return ret;
}

static int rmnet_ctl_submit(struct sk_buff *skb)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	u64 pm_generation;
	int ret;
	int len;
	unsigned long flags;

	if (!ipa3_ctx->rmnet_ctl_enable) {
		IPAERR("low lat pipe not supported\n");
		kfree_skb(skb);
		return -ENXIO;
	}

	spin_lock_irqsave(&rmnet_ctl_ipa3_ctx->tx_lock, flags);
	/* we cannot infinitely queue the packet */
	if (skb_queue_len(&rmnet_ctl_ipa3_ctx->tx_queue) +
	    rmnet_ctl_ipa3_ctx->worker_sending >= RMNET_CTRL_QUEUE_MAX) {
		IPAERR("rmnet_ctl tx queue full\n");
		rmnet_ctl_ipa3_ctx->stats.tx_pkt_dropped++;
		rmnet_ctl_ipa3_ctx->stats.tx_byte_dropped +=
			skb->len;
		spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
			flags);
		kfree_skb(skb);
		return -EAGAIN;
	}

	if (rmnet_ctl_ipa3_ctx->state != IPA_RMNET_CTL_START) {
		IPAERR("bad rmnet_ctl state %d\n",
			rmnet_ctl_ipa3_ctx->state);
		rmnet_ctl_ipa3_ctx->stats.tx_pkt_dropped++;
		rmnet_ctl_ipa3_ctx->stats.tx_byte_dropped +=
			skb->len;
		spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
			flags);
		kfree_skb(skb);
		return -ENETDOWN;
	}

	/* Keep the in-flight worker head ahead of new arrivals on retry. */
	if (rmnet_ctl_ipa3_ctx->worker_sending ||
	    skb_queue_len(&rmnet_ctl_ipa3_ctx->tx_queue)) {
		skb_queue_tail(&rmnet_ctl_ipa3_ctx->tx_queue, skb);
		spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
			flags);
		return 0;
	}

	if (atomic_read(&ipa3_ctx->is_suspend_mode_enabled))
		IPAERR("User %s sent data in suspend mode.\n", current->comm);

	/* rmnet_ctl is calling from atomic context */
	pm_generation = rmnet_ctl_ipa3_ctx->pm_generation;
	ret = ipa_pm_activate(rmnet_ctl_ipa3_ctx->rmnet_ctl_pm_hdl);
	if (ret == -EINPROGRESS) {
		skb_queue_tail(&rmnet_ctl_ipa3_ctx->tx_queue, skb);
		/*
		 * delayed work is required here since we need to
		 * reschedule in the same workqueue context on error
		 */
		queue_delayed_work(rmnet_ctl_ipa3_ctx->wq,
			&rmnet_ctl_wakeup_work, 0);
		spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
			flags);
		return 0;
	} else if (ret) {
		IPAERR("[%s] fatal: ipa pm activate failed %d\n",
			__func__, ret);
		rmnet_ctl_ipa3_ctx->stats.tx_pkt_dropped++;
		rmnet_ctl_ipa3_ctx->stats.tx_byte_dropped +=
			skb->len;
		spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
			flags);
		kfree_skb(skb);
		return ret;
	}
	/* Completion can run before ipa_tx_dp returns. Reserve first. */
	ctx->submitting++;
	atomic_inc(&ctx->stats.outstanding_pkts);
	spin_unlock_irqrestore(&ctx->tx_lock, flags);

	len = skb->len;
	/*
	 * both data packets and command will be routed to
	 * IPA_CLIENT_Q6_WAN_CONS based on DMA settings
	 */
	ret = ipa_tx_dp(IPA_CLIENT_APPS_WAN_LOW_LAT_PROD, skb, NULL);
	spin_lock_irqsave(&ctx->tx_lock, flags);
	ctx->submitting--;
	if (ret) {
		atomic_dec(&ctx->stats.outstanding_pkts);
		if (ret == -EPIPE)
			IPAERR("Low lat fatal: pipe is not valid\n");
		if (ret == -EPIPE || ret == -EINVAL || ret == -EPERM ||
		    pm_generation != rmnet_ctl_ipa3_ctx->pm_generation) {
			rmnet_ctl_ipa3_ctx->stats.tx_pkt_dropped++;
			rmnet_ctl_ipa3_ctx->stats.tx_byte_dropped +=
				skb->len;
			rmnet_ctl_tx_idle(ctx);
			spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock,
				flags);
			kfree_skb(skb);
			return ret;
		}
		/* A non-empty queue diverts all following packets to its tail.
		 * Pair the first enqueue with the existing delayed TX worker.
		 */
		skb_queue_head(&rmnet_ctl_ipa3_ctx->tx_queue, skb);
		queue_delayed_work(rmnet_ctl_ipa3_ctx->wq,
				   &rmnet_ctl_wakeup_work, msecs_to_jiffies(1));
		ret = 0;
		goto out;
	}

	rmnet_ctl_ipa3_ctx->stats.tx_pkt_sent++;
	rmnet_ctl_ipa3_ctx->stats.tx_byte_sent += len;
	ret = 0;

out:
	rmnet_ctl_tx_idle(ctx);
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
	return ret;
}

int ipa_rmnet_ctl_xmit(struct sk_buff *skb)
{
	int ret;

	rcu_read_lock();
	ret = rmnet_ctl_submit(skb);
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL(ipa_rmnet_ctl_xmit);

static void rmnet_ctl_wakeup_ipa(struct work_struct *work)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	struct sk_buff *skb;
	unsigned long flags;
	unsigned int budget;
	int len, ret;

	spin_lock_irqsave(&ctx->tx_lock, flags);
	budget = skb_queue_len(&ctx->tx_queue);
	if (!budget || ctx->state != IPA_RMNET_CTL_START)
		goto unlock;
	ctx->submitting++;
	spin_unlock_irqrestore(&ctx->tx_lock, flags);

	ret = ipa_pm_activate_sync(ctx->rmnet_ctl_pm_hdl);
	spin_lock_irqsave(&ctx->tx_lock, flags);
	if (ret) {
		ctx->submitting--;
		if (ctx->state != IPA_RMNET_CTL_START)
			goto unlock;
		if (ret != -EINVAL && ret != -EPERM &&
		    ctx->head_retries < RMNET_CTRL_HEAD_RETRIES) {
			ctx->head_retries++;
			queue_delayed_work(ctx->wq, &rmnet_ctl_wakeup_work,
					   msecs_to_jiffies(1));
			goto unlock;
		}

		/* The vote failed for this batch. Leave later arrivals alone. */
		IPAERR_RL("rmnet_ctl: PM rejected queued TX: %d\n", ret);
		ctx->head_retries = 0;
		while (budget-- && ctx->state == IPA_RMNET_CTL_START) {
			skb = skb_dequeue(&ctx->tx_queue);
			if (!skb)
				break;
			ctx->stats.tx_pkt_dropped++;
			ctx->stats.tx_byte_dropped += skb->len;
			spin_unlock_irqrestore(&ctx->tx_lock, flags);
			kfree_skb(skb);
			spin_lock_irqsave(&ctx->tx_lock, flags);
		}
		if (ctx->state == IPA_RMNET_CTL_START && skb_queue_len(&ctx->tx_queue))
			queue_delayed_work(ctx->wq, &rmnet_ctl_wakeup_work, 0);
		goto unlock;
	}

	while (budget-- && ctx->state == IPA_RMNET_CTL_START) {
		skb = skb_dequeue(&ctx->tx_queue);
		if (!skb)
			break;
		ctx->worker_sending = true;
		atomic_inc(&ctx->stats.outstanding_pkts);
		len = skb->len;
		spin_unlock_irqrestore(&ctx->tx_lock, flags);
		ret = ipa_tx_dp(IPA_CLIENT_APPS_WAN_LOW_LAT_PROD, skb, NULL);
		spin_lock_irqsave(&ctx->tx_lock, flags);
		ctx->worker_sending = false;
		if (ret)
			atomic_dec(&ctx->stats.outstanding_pkts);
		if (!ret) {
			ctx->stats.tx_pkt_sent++;
			ctx->stats.tx_byte_sent += len;
			ctx->head_retries = 0;
			continue;
		}
		if (ctx->state == IPA_RMNET_CTL_START &&
		    ret != -EPIPE && ret != -EINVAL && ret != -EPERM &&
		    ctx->head_retries < RMNET_CTRL_HEAD_RETRIES) {
			ctx->head_retries++;
			skb_queue_head(&ctx->tx_queue, skb);
			queue_delayed_work(ctx->wq, &rmnet_ctl_wakeup_work,
					   msecs_to_jiffies(1));
			goto deactivate;
		}

		IPAERR_RL("rmnet_ctl: TX rejected: %d\n", ret);
		ctx->head_retries = 0;
		ctx->stats.tx_pkt_dropped++;
		ctx->stats.tx_byte_dropped += len;
		spin_unlock_irqrestore(&ctx->tx_lock, flags);
		kfree_skb(skb);
		spin_lock_irqsave(&ctx->tx_lock, flags);
	}
	if (ctx->state == IPA_RMNET_CTL_START && skb_queue_len(&ctx->tx_queue))
		queue_delayed_work(ctx->wq, &rmnet_ctl_wakeup_work, 0);
deactivate:
	ctx->submitting--;
	rmnet_ctl_tx_idle(ctx);
unlock:
	spin_unlock_irqrestore(&ctx->tx_lock, flags);
}

/**
 * apps_rmnet_ctl_tx_complete_notify() - Rx notify
 *
 * @priv: driver context
 * @evt: event type
 * @data: data provided with event
 *
 * Check that the packet is the one we sent and release it
 * This function will be called in defered context in IPA wq.
 */
static void apps_rmnet_ctl_tx_complete_notify(void *priv,
	enum ipa_dp_evt_type evt, unsigned long data)
{
	struct sk_buff *skb = (struct sk_buff *)data;
	unsigned long flags;

	spin_lock_irqsave(&rmnet_ctl_ipa3_ctx->tx_lock, flags);
	if (evt != IPA_WRITE_DONE) {
		IPAERR("unsupported evt on Tx callback, Drop the packet\n");
		rmnet_ctl_ipa3_ctx->stats.tx_pkt_dropped++;
		rmnet_ctl_ipa3_ctx->stats.tx_byte_dropped += skb->len;
	}
	atomic_dec(&rmnet_ctl_ipa3_ctx->stats.outstanding_pkts);
	rmnet_ctl_tx_idle(rmnet_ctl_ipa3_ctx);
	spin_unlock_irqrestore(&rmnet_ctl_ipa3_ctx->tx_lock, flags);
	kfree_skb(skb);
}

/**
 * apps_rmnet_ctl_receive_notify() - Rmnet_ctl RX notify
 *
 * @priv: driver context
 * @evt: event type
 * @data: data provided with event
 *
 * IPA will pass a packet to the Linux network stack with skb->data
 */
static void apps_rmnet_ctl_receive_notify(void *priv,
	enum ipa_dp_evt_type evt, unsigned long data)
{
	struct rmnet_ctl_ipa3_context *ctx = rmnet_ctl_ipa3_ctx;
	ipa_rmnet_ctl_rx_notify_cb notify;
	void *cookie;
	unsigned long flags;
	struct sk_buff *low_lat_data;
	int len;

	low_lat_data = (struct sk_buff *)data;
	if (low_lat_data == NULL) {
		IPAERR("Rx packet is invalid");
		return;
	}
	len = low_lat_data->len;
	if (evt == IPA_RECEIVE) {
		IPADBG_LOW("Rx packet was received");
		rcu_read_lock();
		spin_lock_irqsave(&ctx->tx_lock, flags);
		notify = ctx->state == IPA_RMNET_CTL_START ? ctx->cb_info.rx_notify_cb : NULL;
		cookie = notify ? ctx->cb_info.rx_notify_cb_user_data : NULL;
		spin_unlock_irqrestore(&ctx->tx_lock, flags);
		if (notify)
			notify(cookie, low_lat_data);
		rcu_read_unlock();
		if (!notify)
			goto fail;
		rmnet_ctl_ipa3_ctx->stats.rx_pkt_rcvd++;
		rmnet_ctl_ipa3_ctx->stats.rx_byte_rcvd +=
			len;
	} else {
		IPAERR("Invalid evt %d received in rmnet_ctl\n", evt);
		goto fail;
	}
	return;

fail:
	kfree_skb(low_lat_data);
	rmnet_ctl_ipa3_ctx->stats.rx_pkt_dropped++;
}


static int ipa3_rmnet_ctl_register_pm_client(void)
{
	int result;
	struct ipa_pm_register_params pm_reg;

	memset(&pm_reg, 0, sizeof(pm_reg));
	pm_reg.name = "rmnet_ctl";
	pm_reg.group = IPA_PM_GROUP_APPS;
	result = ipa_pm_register(&pm_reg, &rmnet_ctl_ipa3_ctx->rmnet_ctl_pm_hdl);
	if (result) {
		IPAERR("failed to create IPA PM client %d\n", result);
		return result;
	}

	rmnet_ctl_ipa3_ctx->pm_registered = true;
	IPAERR("%s register done\n", pm_reg.name);

	return 0;
}

static void ipa3_rmnet_ctl_deregister_pm_client(void)
{
	if (ipa_pm_deactivate_sync(rmnet_ctl_ipa3_ctx->rmnet_ctl_pm_hdl) ||
	    ipa_pm_deregister(rmnet_ctl_ipa3_ctx->rmnet_ctl_pm_hdl)) {
		IPAERR("rmnet_ctl: could not retire PM client\n");
		return;
	}
	rmnet_ctl_ipa3_ctx->pm_registered = false;
}
