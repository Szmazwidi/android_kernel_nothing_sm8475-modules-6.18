// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019-2020, The Linux Foundation. All rights reserved.
 * Copyright (c) 2023, Linaro Ltd
 */
#include <linux/platform_device.h>
#include <linux/device/faux.h>
#include <linux/of.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_device.h>
#include <linux/property.h>
#include <linux/soc/qcom/pdr.h>
#include <linux/usb/typec_mux.h>
#include <linux/gpio/consumer.h>
#include <linux/soc/qcom/qti_pmic_glink.h>
#include "ucsi.h"

/*
 * CLG11: upstream 6.18 ucsi_glink adapted to the vendor qti_pmic_glink client API
 * (pmic_glink_register_client/pmic_glink_write) and the vendor DT node "qcom,ucsi-glink".
 * Same ADSP protocol as the Nothing 5.10 ucsi_glink (owner 32779, opcodes 0x11/0x12/0x13).
 */
#define PMIC_GLINK_OWNER_USBC		32779
#define PMIC_GLINK_MAX_PORTS		3

#define UCSI_BUF_SIZE                   48

#define MSG_TYPE_REQ_RESP               1
#define UCSI_BUF_SIZE                   48

#define UC_NOTIFY_RECEIVER_UCSI         0x0
#define UC_UCSI_READ_BUF_REQ            0x11
#define UC_UCSI_WRITE_BUF_REQ           0x12
#define UC_UCSI_USBC_NOTIFY_IND         0x13

struct ucsi_read_buf_req_msg {
	struct pmic_glink_hdr   hdr;
};

struct ucsi_read_buf_resp_msg {
	struct pmic_glink_hdr   hdr;
	u8                      buf[UCSI_BUF_SIZE];
	u32                     ret_code;
};

struct ucsi_write_buf_req_msg {
	struct pmic_glink_hdr   hdr;
	u8                      buf[UCSI_BUF_SIZE];
	u32                     reserved;
};

struct ucsi_write_buf_resp_msg {
	struct pmic_glink_hdr   hdr;
	u32                     ret_code;
};

struct ucsi_notify_ind_msg {
	struct pmic_glink_hdr   hdr;
	u32                     notification;
	u32                     receiver;
	u32                     reserved;
};

struct pmic_glink_ucsi {
	struct device *dev;

	struct gpio_desc *port_orientation[PMIC_GLINK_MAX_PORTS];

	struct pmic_glink_client *client;
	struct faux_device *fdev;

	struct ucsi *ucsi;
	struct completion read_ack;
	struct completion write_ack;
	struct mutex lock;	/* protects concurrent access to PMIC Glink interface */

	struct work_struct notify_work;
	struct work_struct register_work;
	spinlock_t state_lock;
	/* state_lock protects channel events and notification admission. */
	bool restart_pending;
	bool online;
	bool final_disable;
	bool pd_running;

	u8 read_buf[UCSI_BUF_SIZE];
};

static int pmic_glink_ucsi_read(struct ucsi *__ucsi, unsigned int offset,
				void *val, size_t val_len)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(__ucsi);
	struct ucsi_read_buf_req_msg req = {};
	unsigned long left;
	int ret;

	req.hdr.owner = PMIC_GLINK_OWNER_USBC;
	req.hdr.type = MSG_TYPE_REQ_RESP;
	req.hdr.opcode = UC_UCSI_READ_BUF_REQ;

	if (offset > sizeof(ucsi->read_buf) ||
	    val_len > sizeof(ucsi->read_buf) - offset)
		return -EINVAL;

	mutex_lock(&ucsi->lock);
	if (!READ_ONCE(ucsi->online)) {
		ret = -ENOTCONN;
		goto out_unlock;
	}
	memset(ucsi->read_buf, 0, sizeof(ucsi->read_buf));
	reinit_completion(&ucsi->read_ack);

	ret = pmic_glink_write(ucsi->client, &req, sizeof(req));
	if (ret < 0) {
		dev_err(ucsi->dev, "failed to send UCSI read request: %d\n", ret);
		goto out_unlock;
	}

	left = wait_for_completion_timeout(&ucsi->read_ack, 5 * HZ);
	if (!left) {
		dev_err(ucsi->dev, "timeout waiting for UCSI read response\n");
		ret = -ETIMEDOUT;
		goto out_unlock;
	}

	memcpy(val, &ucsi->read_buf[offset], val_len);
	ret = 0;

out_unlock:
	mutex_unlock(&ucsi->lock);

	return ret;
}

static int pmic_glink_ucsi_read_version(struct ucsi *ucsi, u16 *version)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_VERSION, version, sizeof(*version));
}

static int pmic_glink_ucsi_read_cci(struct ucsi *ucsi, u32 *cci)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_CCI, cci, sizeof(*cci));
}

static int pmic_glink_ucsi_read_message_in(struct ucsi *ucsi, void *val, size_t val_len)
{
	return pmic_glink_ucsi_read(ucsi, UCSI_MESSAGE_IN, val, val_len);
}

static int pmic_glink_ucsi_locked_write(struct pmic_glink_ucsi *ucsi, unsigned int offset,
					const void *val, size_t val_len)
{
	struct ucsi_write_buf_req_msg req = {};
	unsigned long left;
	int ret;

	req.hdr.owner = PMIC_GLINK_OWNER_USBC;
	req.hdr.type = MSG_TYPE_REQ_RESP;
	req.hdr.opcode = UC_UCSI_WRITE_BUF_REQ;
	if (offset > sizeof(req.buf) || val_len > sizeof(req.buf) - offset)
		return -EINVAL;
	memcpy(&req.buf[offset], val, val_len);

	reinit_completion(&ucsi->write_ack);

	ret = pmic_glink_write(ucsi->client, &req, sizeof(req));
	if (ret < 0) {
		dev_err(ucsi->dev, "failed to send UCSI write request: %d\n", ret);
		return ret;
	}

	left = wait_for_completion_timeout(&ucsi->write_ack, 5 * HZ);
	if (!left) {
		dev_err(ucsi->dev, "timeout waiting for UCSI write response\n");
		return -ETIMEDOUT;
	}

	return 0;
}

static int pmic_glink_ucsi_async_control(struct ucsi *__ucsi, u64 command)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(__ucsi);
	int ret;

	mutex_lock(&ucsi->lock);
	if (READ_ONCE(ucsi->online) ||
	    (command == UCSI_SET_NOTIFICATION_ENABLE && READ_ONCE(ucsi->final_disable)))
		ret = pmic_glink_ucsi_locked_write(ucsi, UCSI_CONTROL, &command, sizeof(command));
	else
		ret = -ENOTCONN;
	mutex_unlock(&ucsi->lock);

	return ret;
}

static void pmic_glink_ucsi_update_connector(struct ucsi_connector *con)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(con->ucsi);

	if (!con->num || con->num > PMIC_GLINK_MAX_PORTS ||
	    !ucsi->port_orientation[con->num - 1])
		return;

	con->typec_cap.orientation_aware = true;
}

static void pmic_glink_ucsi_connector_status(struct ucsi_connector *con)
{
	struct pmic_glink_ucsi *ucsi = ucsi_get_drvdata(con->ucsi);
	int orientation;

	if (!UCSI_CONSTAT(con, CONNECTED)) {
		typec_set_orientation(con->port, TYPEC_ORIENTATION_NONE);
		return;
	}

	if (!con->num || con->num > PMIC_GLINK_MAX_PORTS ||
	    !ucsi->port_orientation[con->num - 1])
		return;

	orientation = gpiod_get_value(ucsi->port_orientation[con->num - 1]);
	if (orientation >= 0) {
		typec_set_orientation(con->port,
				      orientation ?
				      TYPEC_ORIENTATION_REVERSE :
				      TYPEC_ORIENTATION_NORMAL);
	}
}

static const struct ucsi_operations pmic_glink_ucsi_ops = {
	.read_version = pmic_glink_ucsi_read_version,
	.read_cci = pmic_glink_ucsi_read_cci,
	.poll_cci = pmic_glink_ucsi_read_cci,
	.read_message_in = pmic_glink_ucsi_read_message_in,
	.sync_control = ucsi_sync_control_common,
	.async_control = pmic_glink_ucsi_async_control,
	.update_connector = pmic_glink_ucsi_update_connector,
	.connector_status = pmic_glink_ucsi_connector_status,
};

static void pmic_glink_ucsi_read_ack(struct pmic_glink_ucsi *ucsi, const void *data, int len)
{
	const struct ucsi_read_buf_resp_msg *resp = data;

	if (resp->ret_code) {
		dev_err(ucsi->dev, "UCSI read rejected by firmware, ret_code %u\n", resp->ret_code);
		return;
	}

	memcpy(ucsi->read_buf, resp->buf, UCSI_BUF_SIZE);
	complete(&ucsi->read_ack);
}

static void pmic_glink_ucsi_write_ack(struct pmic_glink_ucsi *ucsi, const void *data, int len)
{
	const struct ucsi_write_buf_resp_msg *resp = data;

	if (resp->ret_code) {
		dev_err(ucsi->dev, "UCSI write rejected by firmware, ret_code %u\n", resp->ret_code);
		return;
	}

	complete(&ucsi->write_ack);
}

static void pmic_glink_ucsi_notify(struct work_struct *work)
{
	struct pmic_glink_ucsi *ucsi = container_of(work, struct pmic_glink_ucsi, notify_work);
	u32 cci;
	int ret;

	ret = pmic_glink_ucsi_read(ucsi->ucsi, UCSI_CCI, &cci, sizeof(cci));
	if (ret) {
		dev_err(ucsi->dev, "failed to read CCI on notification\n");
		return;
	}

	ucsi_notify_common(ucsi->ucsi, cci);
}

/* Only register_work, or remove after joining it, owns the core instance. */
static void pmic_glink_ucsi_stop(struct pmic_glink_ucsi *ucsi, bool registered,
				 bool removing)
{
	unsigned long flags;

	spin_lock_irqsave(&ucsi->state_lock, flags);
	WRITE_ONCE(ucsi->final_disable, removing && ucsi->online);
	WRITE_ONCE(ucsi->online, false);
	spin_unlock_irqrestore(&ucsi->state_lock, flags);
	cancel_work_sync(&ucsi->notify_work);

	if (registered)
		ucsi_unregister(ucsi->ucsi);
	WRITE_ONCE(ucsi->final_disable, false);
	ucsi_destroy(ucsi->ucsi);
	ucsi->ucsi = NULL;
}

static void pmic_glink_ucsi_register(struct work_struct *work)
{
	struct pmic_glink_ucsi *ucsi = container_of(work, struct pmic_glink_ucsi, register_work);
	struct ucsi *core;
	unsigned long flags;
	bool restart, running;
	int ret;

	spin_lock_irqsave(&ucsi->state_lock, flags);
	restart = ucsi->restart_pending;
	ucsi->restart_pending = false;
	running = ucsi->pd_running;
	spin_unlock_irqrestore(&ucsi->state_lock, flags);

	if (restart && ucsi->ucsi)
		pmic_glink_ucsi_stop(ucsi, true, false);
	if (!running || ucsi->ucsi)
		return;

	core = ucsi_create(&ucsi->fdev->dev, &pmic_glink_ucsi_ops);
	if (IS_ERR(core)) {
		dev_err(ucsi->dev, "UCSI allocation failed: %ld\n", PTR_ERR(core));
		return;
	}
	core->quirks = UCSI_DELAY_DEVICE_PDOS;
	ucsi_set_drvdata(core, ucsi);

	spin_lock_irqsave(&ucsi->state_lock, flags);
	if (!ucsi->pd_running || ucsi->restart_pending) {
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
		ucsi_destroy(core);
		return;
	}
	ucsi->ucsi = core;
	WRITE_ONCE(ucsi->online, true);
	spin_unlock_irqrestore(&ucsi->state_lock, flags);

	/* Registration reads the version and can start core work immediately. */
	ret = ucsi_register(core);
	if (ret) {
		pmic_glink_ucsi_stop(ucsi, false, false);
		dev_info(ucsi->dev, "UCSI registration deferred (%d)\n", ret);
	}
}

static int pmic_glink_ucsi_callback(void *priv, void *data, size_t len)
{
	struct pmic_glink_ucsi *ucsi = priv;
	const struct pmic_glink_hdr *hdr = data;
	unsigned long flags;

	if (!data || len < sizeof(*hdr))
		return -EINVAL;

	switch (le32_to_cpu(hdr->opcode)) {
	case UC_UCSI_READ_BUF_REQ:
		if (len < sizeof(struct ucsi_read_buf_resp_msg))
			return -EINVAL;
		pmic_glink_ucsi_read_ack(ucsi, data, len);
		break;
	case UC_UCSI_WRITE_BUF_REQ:
		if (len < sizeof(struct ucsi_write_buf_resp_msg))
			return -EINVAL;
		pmic_glink_ucsi_write_ack(ucsi, data, len);
		break;
	case UC_UCSI_USBC_NOTIFY_IND:
		/* Initial registration also reads the current connector indication. */
		spin_lock_irqsave(&ucsi->state_lock, flags);
		if (ucsi->online)
			schedule_work(&ucsi->notify_work);
		spin_unlock_irqrestore(&ucsi->state_lock, flags);
		break;
	}
	return 0;
}

static void pmic_glink_ucsi_state_cb(void *priv, enum pmic_glink_state state)
{
	struct pmic_glink_ucsi *ucsi = priv;
	unsigned long flags;

	spin_lock_irqsave(&ucsi->state_lock, flags);
	ucsi->pd_running = (state == PMIC_GLINK_STATE_UP);
	if (!ucsi->pd_running) {
		/* Preserve a DOWN even if UP arrives before register_work runs. */
		ucsi->restart_pending = true;
		WRITE_ONCE(ucsi->online, false);
		WRITE_ONCE(ucsi->final_disable, false);
	}
	if (ucsi->client)
		schedule_work(&ucsi->register_work);
	spin_unlock_irqrestore(&ucsi->state_lock, flags);
}

static void pmic_glink_ucsi_destroy_fdev(void *data)
{
	faux_device_destroy(data);
}

static int pmic_glink_ucsi_probe(struct platform_device *pdev)
{
	struct pmic_glink_ucsi *ucsi;
	struct device *dev = &pdev->dev;
	struct pmic_glink_client_data client_data = {};
	struct pmic_glink_client *client;
	unsigned long flags;
	int ret;

	ucsi = devm_kzalloc(dev, sizeof(*ucsi), GFP_KERNEL);
	if (!ucsi)
		return -ENOMEM;

	ucsi->dev = dev;
	dev_set_drvdata(dev, ucsi);

	INIT_WORK(&ucsi->notify_work, pmic_glink_ucsi_notify);
	INIT_WORK(&ucsi->register_work, pmic_glink_ucsi_register);
	init_completion(&ucsi->read_ack);
	init_completion(&ucsi->write_ack);
	spin_lock_init(&ucsi->state_lock);
	mutex_init(&ucsi->lock);

	/*
	 * CLG15 v3: the UCSI core looks up a USB role switch through the connector fwnode
	 * (graph to ssusb@a600000). The Pong USB glue is peripheral-only and registers no
	 * role switch, so ucsi_init() deferred forever and re-reset the PPM every 100 ms.
	 * Give the UCSI core a faux child device without DT children: connectors get no
	 * fwnode, no role switch is looked up, and the Type-C ports register (no OTG).
	 */
	ucsi->fdev = faux_device_create("ucsi_glink_qti_ppm", dev, NULL);
	if (!ucsi->fdev)
		return -ENOMEM;

	ret = devm_add_action_or_reset(dev, pmic_glink_ucsi_destroy_fdev, ucsi->fdev);
	if (ret)
		return ret;

	device_for_each_child_node_scoped(dev, fwnode) {
		struct gpio_desc *desc;
		u32 port;

		/* The vendor DT has a single connector without "reg" */
		if (fwnode_property_read_u32(fwnode, "reg", &port) < 0)
			port = 0;

		if (port >= PMIC_GLINK_MAX_PORTS) {
			dev_warn(dev, "invalid connector number, ignoring\n");
			continue;
		}

		desc = devm_gpiod_get_index_optional(dev, "orientation", port, GPIOD_IN);

		/* If GPIO isn't found, continue */
		if (!desc)
			continue;

		if (IS_ERR(desc))
			return dev_err_probe(dev, PTR_ERR(desc),
					     "unable to acquire orientation gpio\n");

		ucsi->port_orientation[port] = desc;
	}

	client_data.name = "ucsi";
	client_data.id = PMIC_GLINK_OWNER_USBC;
	client_data.priv = ucsi;
	client_data.msg_cb = pmic_glink_ucsi_callback;
	client_data.state_cb = pmic_glink_ucsi_state_cb;
	/* The provider can report a state change before registration returns. */
	ucsi->pd_running = true;
	client = pmic_glink_register_client(dev, &client_data);
	if (IS_ERR(client))
		return PTR_ERR(client);

	spin_lock_irqsave(&ucsi->state_lock, flags);
	ucsi->client = client;
	schedule_work(&ucsi->register_work);
	spin_unlock_irqrestore(&ucsi->state_lock, flags);

	return 0;
}

static void pmic_glink_ucsi_remove(struct platform_device *pdev)
{
	struct pmic_glink_ucsi *ucsi = dev_get_drvdata(&pdev->dev);

	/* Join the sole owner before destroying the last registered instance. */
	disable_work_sync(&ucsi->register_work);
	if (ucsi->ucsi)
		pmic_glink_ucsi_stop(ucsi, true, true);

	pmic_glink_unregister_client(ucsi->client);
}

static const struct of_device_id pmic_glink_ucsi_match[] = {
	{ .compatible = "qcom,ucsi-glink" },
	{}
};
MODULE_DEVICE_TABLE(of, pmic_glink_ucsi_match);

static struct platform_driver pmic_glink_ucsi_driver = {
	.probe = pmic_glink_ucsi_probe,
	.remove = pmic_glink_ucsi_remove,
	.driver = {
		.name = "ucsi_glink_qti",
		.of_match_table = pmic_glink_ucsi_match,
	},
};
module_platform_driver(pmic_glink_ucsi_driver);

MODULE_DESCRIPTION("Qualcomm PMIC GLINK UCSI driver");
MODULE_LICENSE("GPL");
