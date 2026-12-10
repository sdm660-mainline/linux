// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015, Sony Mobile Communications Inc.
 * Copyright (c) 2013, The Linux Foundation. All rights reserved.
 */

#include <linux/delay.h>
#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/rpmsg.h>
#include <linux/soc/qcom/qrtr.h>

#include "qrtr.h"

struct qrtr_smd_dev {
	struct qrtr_endpoint ep;
	struct rpmsg_endpoint *channel;
	struct device *dev;
};

struct qrtr_new_server {
	struct qrtr_smd_dev *parent;
	unsigned int node;
	unsigned int port;
	u16 service;
	u16 instance;

	struct work_struct work;
};

struct qrtr_del_server {
	struct qrtr_smd_dev *parent;
	unsigned int port;

	struct work_struct work;
};

static int qcom_smd_qrtr_device_match(struct device *dev, const struct device_driver *drv)
{
	struct qrtr_device *qdev = to_qrtr_device(dev);
	struct qrtr_driver *qdrv = to_qrtr_driver(drv);
	const struct qrtr_device_id *id = qdrv->id_table;

	if (!id)
		return 0;

	while (id->service != 0) {
		if (id->service == qdev->service && id->instance == qdev->instance)
			return 1;
		id++;
	}

	return 0;
}

static int qcom_smd_qrtr_uevent(const struct device *dev, struct kobj_uevent_env *env)
{
	const struct qrtr_device *qdev = to_qrtr_device(dev);

	return add_uevent_var(env, "MODALIAS=%s%x:%x", QRTR_MODULE_PREFIX, qdev->service,
			      qdev->instance);
}

static int qcom_smd_qrtr_device_probe(struct device *dev)
{
	struct qrtr_device *qdev = to_qrtr_device(dev);
	struct qrtr_driver *qdrv = to_qrtr_driver(dev->driver);

	return qdrv->probe(qdev);
}

static void qcom_smd_qrtr_device_remove(struct device *dev)
{
	struct qrtr_device *qdev = to_qrtr_device(dev);
	struct qrtr_driver *qdrv = to_qrtr_driver(dev->driver);

	if (qdrv->remove)
		qdrv->remove(qdev);
}

const struct bus_type qrtr_bus = {
	.name		= "qrtr",
	.match		= qcom_smd_qrtr_device_match,
	.uevent		= qcom_smd_qrtr_uevent,
	.probe		= qcom_smd_qrtr_device_probe,
	.remove		= qcom_smd_qrtr_device_remove,
};
EXPORT_SYMBOL_GPL(qrtr_bus);

int __qrtr_driver_register(struct qrtr_driver *drv, struct module *owner)
{
	drv->driver.bus = &qrtr_bus;
	drv->driver.owner = owner;

	return driver_register(&drv->driver);
}
EXPORT_SYMBOL_GPL(__qrtr_driver_register);

void qrtr_driver_unregister(struct qrtr_driver *drv)
{
	driver_unregister(&drv->driver);
}
EXPORT_SYMBOL_GPL(qrtr_driver_unregister);

static void qcom_smd_qrtr_dev_release(struct device *dev)
{
	struct qrtr_device *qdev = to_qrtr_device(dev);

	kfree(qdev);
}

static int qcom_smd_qrtr_match_device_by_port(struct device *dev, const void *data)
{
	struct qrtr_device *qdev = to_qrtr_device(dev);
	unsigned int port = *(unsigned int *)data;

	return qdev->port == port;
}

static void qcom_smd_qrtr_add_device_worker(struct work_struct *work)
{
	struct qrtr_new_server *new_server = container_of(work, struct qrtr_new_server, work);
	struct qrtr_smd_dev *qsdev = new_server->parent;
	struct qrtr_device *qdev;
	int ret;

	qdev = kzalloc(sizeof(*qdev), GFP_KERNEL);
	if (!qdev)
		return;

	qdev->node = new_server->node;
	qdev->port = new_server->port;
	qdev->service = new_server->service;
	qdev->instance = new_server->instance;

	devm_kfree(qsdev->dev, new_server);

	dev_set_name(&qdev->dev, "%d-%d", qdev->node, qdev->port);

	qdev->dev.bus = &qrtr_bus;
	qdev->dev.parent = qsdev->dev;
	qdev->dev.release = qcom_smd_qrtr_dev_release;
	qdev->dev.driver = NULL;

	ret = device_register(&qdev->dev);
	if (ret) {
		dev_err(qsdev->dev, "Failed to register QRTR device: %pe\n", ERR_PTR(ret));
		put_device(&qdev->dev);
	}
}

static void qcom_smd_qrtr_del_device_worker(struct work_struct *work)
{
	struct qrtr_del_server *del_server = container_of(work, struct qrtr_del_server, work);
	struct qrtr_smd_dev *qsdev = del_server->parent;
	struct device *dev = device_find_child(qsdev->dev, &del_server->port,
					       qcom_smd_qrtr_match_device_by_port);

	devm_kfree(qsdev->dev, del_server);

	if (dev)
		device_unregister(dev);
}

static int qcom_smd_qrtr_add_device(struct qrtr_endpoint *parent, unsigned int node,
				    unsigned int port, u16 service, u16 instance)
{
	struct qrtr_smd_dev *qsdev = container_of(parent, struct qrtr_smd_dev, ep);
	struct qrtr_new_server *new_server;

	new_server = devm_kzalloc(qsdev->dev, sizeof(struct qrtr_new_server), GFP_ATOMIC);
	if (!new_server)
		return -ENOMEM;

	new_server->parent = qsdev;
	new_server->node = node;
	new_server->port = port;
	new_server->service = service;
	new_server->instance = instance;

	INIT_WORK(&new_server->work, qcom_smd_qrtr_add_device_worker);
	schedule_work(&new_server->work);

	return 0;
}

static int qcom_smd_qrtr_del_device(struct qrtr_endpoint *parent, unsigned int port)
{
	struct qrtr_smd_dev *qsdev = container_of(parent, struct qrtr_smd_dev, ep);
	struct qrtr_del_server *del_server;

	del_server = devm_kzalloc(qsdev->dev, sizeof(struct qrtr_del_server), GFP_ATOMIC);
	if (!del_server)
		return -ENOMEM;

	del_server->parent = qsdev;
	del_server->port = port;

	INIT_WORK(&del_server->work, qcom_smd_qrtr_del_device_worker);
	schedule_work(&del_server->work);

	return 0;
}

static int qcom_smd_qrtr_device_unregister(struct device *dev, void *data)
{
	device_unregister(dev);

	return 0;
}

/* The rpmsg core opens the channel before it calls our probe, so the remote
 * may send packets before the QRTR endpoint is registered. SMD retries a
 * packet whose callback fails, but GLINK drops it, and losing the remote's
 * HELLO this way leaves the link without any service announcements. Packets
 * that arrive while the driver data is not set are therefore held in a
 * device resource. Once the endpoint is registered, probe posts them under
 * the lock and sets the driver data in the same section when none is left;
 * if probe fails or the driver is unbound, the driver core frees them.
 *
 * One lock for all devices is enough: the callback takes it only while the
 * driver data is not set, and before probe there is no per-device place to
 * keep a lock.
 */
static DEFINE_SPINLOCK(qrtr_smd_held_lock);

/* Packets are held only until probe posts them. Usually that is the
 * remote's HELLO and a few NEW_SERVER messages. Once this many packets are
 * held, the callback returns -EAGAIN, as it did before packets were held:
 * SMD keeps the packet in its FIFO and stops reading, GLINK drops it.
 */
#define QRTR_SMD_MAX_HELD	32

/* qrtr_endpoint_post() allocates with GFP_ATOMIC. When that failed before
 * packets were held, SMD kept the packet in its FIFO and tried it again
 * later. So probe tries a held packet again too, after a short sleep
 * without the lock that gives reclaim a chance. The sleeps are counted for
 * the whole drain, not per packet: at most nine (0.1 to 0.2 s, depending on
 * HZ). After the last one, a packet that still fails is dropped.
 */
#define QRTR_SMD_POST_SLEEPS	9
#define QRTR_SMD_POST_SLEEP_MS	10

static void qcom_smd_qrtr_held_release(struct device *dev, void *res)
{
	__skb_queue_purge(res);
}

static int qcom_smd_qrtr_post(struct qrtr_smd_dev *qsdev, void *data, int len)
{
	int rc;

	rc = qrtr_endpoint_post(&qsdev->ep, data, len);
	if (rc == -EINVAL) {
		dev_err(qsdev->dev, "invalid ipcrouter packet\n");
		/* return 0 to let smd drop the packet */
		rc = 0;
	}

	return rc;
}

static int qcom_smd_qrtr_hold(struct rpmsg_device *rpdev, void *data, int len)
{
	struct qrtr_smd_dev *qsdev;
	struct sk_buff_head *held;
	struct sk_buff *skb;
	unsigned long flags;
	int rc = 0;

	spin_lock_irqsave(&qrtr_smd_held_lock, flags);

	/* probe may have finished in the meantime */
	qsdev = dev_get_drvdata(&rpdev->dev);
	if (qsdev) {
		rc = qcom_smd_qrtr_post(qsdev, data, len);
		goto out;
	}

	/* alloc_skb() takes an unsigned size; drop it as an invalid packet */
	if (len <= 0) {
		dev_err(&rpdev->dev, "invalid ipcrouter packet\n");
		goto out;
	}

	held = devres_find(&rpdev->dev, qcom_smd_qrtr_held_release, NULL, NULL);
	if (!held) {
		held = devres_alloc(qcom_smd_qrtr_held_release, sizeof(*held),
				    GFP_ATOMIC);
		if (!held) {
			rc = -ENOMEM;
			goto out;
		}
		__skb_queue_head_init(held);
		devres_add(&rpdev->dev, held);
	}

	if (skb_queue_len(held) >= QRTR_SMD_MAX_HELD) {
		rc = -EAGAIN;
		goto out;
	}

	skb = alloc_skb(len, GFP_ATOMIC);
	if (!skb) {
		rc = -ENOMEM;
		goto out;
	}
	skb_put_data(skb, data, len);
	__skb_queue_tail(held, skb);

out:
	spin_unlock_irqrestore(&qrtr_smd_held_lock, flags);

	return rc;
}

/* Post the packets held during probe, then publish @qsdev. This runs under
 * qrtr_smd_held_lock with interrupts disabled, as qrtr_endpoint_post() runs
 * in the transports' interrupt handlers, and the driver data is set in the
 * same section once no held packet is left. While the lock is held, the
 * callback can't hold anything new, so one pass takes at most
 * QRTR_SMD_MAX_HELD packets. The lock is dropped only for the sleeps after
 * -ENOMEM, so there are at most QRTR_SMD_POST_SLEEPS + 1 passes.
 */
static void qcom_smd_qrtr_post_held(struct rpmsg_device *rpdev,
				    struct qrtr_smd_dev *qsdev,
				    unsigned int *posted, unsigned int *dropped,
				    int *last_err)
{
	struct sk_buff_head *held;
	unsigned int sleeps = 0;
	struct sk_buff *skb;
	unsigned long flags;
	int rc;

	spin_lock_irqsave(&qrtr_smd_held_lock, flags);

	for (;;) {
		held = devres_find(&rpdev->dev, qcom_smd_qrtr_held_release,
				   NULL, NULL);
		skb = held ? skb_peek(held) : NULL;
		if (!skb) {
			dev_set_drvdata(&rpdev->dev, qsdev);
			break;
		}

		rc = qrtr_endpoint_post(&qsdev->ep, skb->data, skb->len);
		if (rc == -ENOMEM && sleeps < QRTR_SMD_POST_SLEEPS) {
			/* keep it at the head and try again after a sleep */
			spin_unlock_irqrestore(&qrtr_smd_held_lock, flags);
			msleep(QRTR_SMD_POST_SLEEP_MS);
			sleeps++;
			spin_lock_irqsave(&qrtr_smd_held_lock, flags);
			continue;
		}

		__skb_unlink(skb, held);
		if (rc) {
			*last_err = rc;
			kfree_skb(skb);
			(*dropped)++;
		} else {
			consume_skb(skb);
			(*posted)++;
		}
	}

	spin_unlock_irqrestore(&qrtr_smd_held_lock, flags);
}

/* from smd to qrtr */
static int qcom_smd_qrtr_callback(struct rpmsg_device *rpdev,
				  void *data, int len, void *priv, u32 addr)
{
	struct qrtr_smd_dev *qsdev = dev_get_drvdata(&rpdev->dev);

	if (!qsdev)
		return qcom_smd_qrtr_hold(rpdev, data, len);

	return qcom_smd_qrtr_post(qsdev, data, len);
}

/* from qrtr to smd */
static int qcom_smd_qrtr_send(struct qrtr_endpoint *ep, struct sk_buff *skb)
{
	struct qrtr_smd_dev *qsdev = container_of(ep, struct qrtr_smd_dev, ep);
	int rc;

	rc = skb_linearize(skb);
	if (rc)
		goto out;

	rc = rpmsg_send(qsdev->channel, skb->data, skb->len);

out:
	if (rc)
		kfree_skb(skb);
	else
		consume_skb(skb);
	return rc;
}

static int qcom_smd_qrtr_probe(struct rpmsg_device *rpdev)
{
	unsigned int posted = 0, dropped = 0;
	struct qrtr_smd_dev *qsdev;
	int last_err = 0;
	int rc;

	qsdev = devm_kzalloc_obj(&rpdev->dev, *qsdev);
	if (!qsdev)
		return -ENOMEM;

	qsdev->channel = rpdev->ept;
	qsdev->dev = &rpdev->dev;
	qsdev->ep.xmit = qcom_smd_qrtr_send;
	qsdev->ep.add_device = qcom_smd_qrtr_add_device;
	qsdev->ep.del_device = qcom_smd_qrtr_del_device;

	rc = qrtr_endpoint_register(&qsdev->ep, QRTR_EP_NID_AUTO);
	if (rc)
		return rc;

	qcom_smd_qrtr_post_held(rpdev, qsdev, &posted, &dropped, &last_err);
	if (dropped)
		dev_warn(&rpdev->dev,
			 "dropped %u of %u packets held during probe, last error %d\n",
			 dropped, posted + dropped, last_err);

	dev_dbg(&rpdev->dev,
		"Qualcomm SMD QRTR driver probed, held packets: %u posted, %u dropped\n",
		posted, dropped);

	return 0;
}

static void qcom_smd_qrtr_remove(struct rpmsg_device *rpdev)
{
	struct qrtr_smd_dev *qsdev = dev_get_drvdata(&rpdev->dev);

	device_for_each_child(qsdev->dev, NULL, qcom_smd_qrtr_device_unregister);

	qrtr_endpoint_unregister(&qsdev->ep);

	dev_set_drvdata(&rpdev->dev, NULL);
}

static const struct rpmsg_device_id qcom_smd_qrtr_smd_match[] = {
	{ "IPCRTR" },
	{}
};

static struct rpmsg_driver qcom_smd_qrtr_driver = {
	.probe = qcom_smd_qrtr_probe,
	.remove = qcom_smd_qrtr_remove,
	.callback = qcom_smd_qrtr_callback,
	.id_table = qcom_smd_qrtr_smd_match,
	.drv = {
		.name = "qcom_smd_qrtr",
	},
};

static int __init qcom_smd_qrtr_init(void)
{
	int ret;

	ret = bus_register(&qrtr_bus);
	if (!ret)
		ret = register_rpmsg_driver(&qcom_smd_qrtr_driver);
	else
		bus_unregister(&qrtr_bus);

	return ret;
}

static void __exit qcom_smd_qrtr_exit(void)
{
	bus_unregister(&qrtr_bus);
	unregister_rpmsg_driver(&qcom_smd_qrtr_driver);
}

subsys_initcall(qcom_smd_qrtr_init);
module_exit(qcom_smd_qrtr_exit);

MODULE_ALIAS("rpmsg:IPCRTR");
MODULE_DESCRIPTION("Qualcomm IPC-Router SMD interface driver");
MODULE_LICENSE("GPL v2");
