// SPDX-License-Identifier: GPL-2.0-only
/*
 * mca property access over PMIC Glink: reads and writes ADSP charger
 * properties and forwards glink state changes and notifications to the
 * registered mca clients.
 */
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/soc/qcom/qti_pmic_glink.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_adsp_glink"

#define MCA_GLINK_MSG_OWNER		0x800a
#define MCA_GLINK_MSG_TYPE_REQ_RESP	1
#define MCA_GLINK_MSG_TYPE_NOTIFY	2
#define MCA_GLINK_OPCODE_READ		1
#define MCA_GLINK_OPCODE_WRITE		2
#define MCA_GLINK_DATA_SIZE		256
#define MCA_GLINK_WAIT_MS		1000

struct mca_glink_req_msg {
	struct pmic_glink_hdr hdr;
	u32 property_id;
	u32 seq_num;
	u8 data[MCA_GLINK_DATA_SIZE];
};

struct mca_glink_resp_msg {
	struct pmic_glink_hdr hdr;
	u32 property_id;
	u32 ret_code;
	u32 seq_num;
	u8 data[MCA_GLINK_DATA_SIZE];
};

struct mca_glink_notify_msg {
	struct pmic_glink_hdr hdr;
	u32 notification;
	u8 data[MCA_GLINK_DATA_SIZE];
};

static_assert(sizeof(struct mca_glink_req_msg) == 0x114);
static_assert(sizeof(struct mca_glink_resp_msg) == 0x118);

struct mca_adsp_glink_ops {
	void (*state_cb)(void *data);
	void (*sync_cb)(void *data);
	void (*notify_cb)(int type, void *buf, int len, void *data);
};

struct mca_adsp_glink_ops_node {
	struct list_head list;
	void *data;
	struct mca_adsp_glink_ops *ops;
};

struct mca_adsp_glink_data {
	struct device *dev;
	struct pmic_glink_client *client;
	/* serializes requests: one property transfer in flight at a time */
	struct mutex rw_lock;
	struct completion ack;
	int state;
	struct work_struct sync_work;
	int prop_id;
	int ret;
	u32 seq_num;
	u8 data[MCA_GLINK_DATA_SIZE];
};

static_assert(offsetof(struct mca_adsp_glink_data, ack) == 0x40);
static_assert(offsetof(struct mca_adsp_glink_data, state) == 0x60);
static_assert(offsetof(struct mca_adsp_glink_data, sync_work) == 0x68);

static struct mca_adsp_glink_data *g_mca_adsp_glink;
static LIST_HEAD(g_mca_adsp_glink_ops_head);

static int mca_adsp_glink_write(struct mca_adsp_glink_data *glink, struct mca_glink_req_msg *msg)
{
	int ret;

	if (!glink->state) {
		mca_log_err("glink state is down\n");
		return -ENOTCONN;
	}

	reinit_completion(&glink->ack);
	glink->prop_id = msg->property_id;
	ret = pmic_glink_write(glink->client, msg, sizeof(*msg));
	if (ret)
		return ret;

	if (!wait_for_completion_timeout(&glink->ack, msecs_to_jiffies(MCA_GLINK_WAIT_MS))) {
		mca_log_err("timed out sending message, prop_id: %d\n", glink->prop_id);
		glink->prop_id = -1;
		glink->ret = 0;
		return -ETIMEDOUT;
	}

	ret = glink->ret;
	glink->prop_id = -1;
	glink->ret = 0;

	return ret;
}

int mca_adsp_glink_write_prop(unsigned int prop_id, void *data, int data_size)
{
	struct mca_adsp_glink_data *glink = g_mca_adsp_glink;
	struct mca_glink_req_msg msg = { };
	int ret;

	if (!data || data_size < 0 || data_size >= MCA_GLINK_DATA_SIZE || !glink)
		return -1;

	mutex_lock(&glink->rw_lock);
	msg.hdr.owner = MCA_GLINK_MSG_OWNER;
	msg.hdr.type = MCA_GLINK_MSG_TYPE_REQ_RESP;
	msg.hdr.opcode = MCA_GLINK_OPCODE_WRITE;
	msg.property_id = prop_id;
	msg.seq_num = ++glink->seq_num;
	memcpy(msg.data, data, data_size);
	ret = mca_adsp_glink_write(glink, &msg);
	mutex_unlock(&glink->rw_lock);

	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_write_prop);

int mca_adsp_glink_read_prop(unsigned int prop_id, void *data, int data_size)
{
	struct mca_adsp_glink_data *glink = g_mca_adsp_glink;
	struct mca_glink_req_msg msg = { };
	int ret;

	if (!data || data_size < 0 || data_size >= MCA_GLINK_DATA_SIZE || !glink)
		return -1;

	mutex_lock(&glink->rw_lock);
	msg.hdr.owner = MCA_GLINK_MSG_OWNER;
	msg.hdr.type = MCA_GLINK_MSG_TYPE_REQ_RESP;
	msg.hdr.opcode = MCA_GLINK_OPCODE_READ;
	msg.property_id = prop_id;
	msg.seq_num = ++glink->seq_num;
	ret = mca_adsp_glink_write(glink, &msg);
	if (!ret) {
		memcpy(data, glink->data, data_size);
		memset(glink->data, 0, sizeof(glink->data));
	}
	mutex_unlock(&glink->rw_lock);

	return ret;
}
EXPORT_SYMBOL(mca_adsp_glink_read_prop);

int mca_adsp_glink_resister_ops(struct mca_adsp_glink_ops *ops, void *data)
{
	struct mca_adsp_glink_ops_node *node;

	node = kmalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		return -ENOMEM;

	node->data = data;
	node->ops = ops;
	list_add_tail(&node->list, &g_mca_adsp_glink_ops_head);

	return 0;
}
EXPORT_SYMBOL(mca_adsp_glink_resister_ops);

static void mca_adsp_glink_state_cb(void *priv, enum pmic_glink_state state)
{
	struct mca_adsp_glink_data *glink = priv;
	struct mca_adsp_glink_ops_node *node;

	glink->state = state;
	if (state == PMIC_GLINK_STATE_UP) {
		schedule_work(&glink->sync_work);
		return;
	}

	list_for_each_entry(node, &g_mca_adsp_glink_ops_head, list) {
		if (node->ops->state_cb)
			node->ops->state_cb(node->data);
	}
}

static void mca_adsp_glink_handle_notification(struct mca_adsp_glink_data *glink,
					       struct mca_glink_notify_msg *msg)
{
	struct mca_adsp_glink_ops_node *node;

	mca_log_info("mca_adsp receive notification %d\n", msg->notification);

	list_for_each_entry(node, &g_mca_adsp_glink_ops_head, list) {
		if (node->ops->notify_cb)
			node->ops->notify_cb(msg->notification, msg->data, sizeof(msg->data),
					     node->data);
	}
}

static void mca_adsp_glink_handle_message(struct mca_adsp_glink_data *glink,
					  struct mca_glink_resp_msg *resp, size_t len)
{
	if (len != sizeof(*resp) || resp->ret_code) {
		mca_log_err("glink retcode error, property_id: %d, retcode: %d, len: %lu %lu\n",
			    resp->property_id, resp->ret_code, len, sizeof(*resp));
		glink->ret = resp->ret_code;
		complete(&glink->ack);
		return;
	}

	if (resp->seq_num != glink->seq_num) {
		mca_log_err("invalid seq_num: %d != %d\n", resp->seq_num, glink->seq_num);
		return;
	}

	if (resp->hdr.opcode == MCA_GLINK_OPCODE_READ)
		memcpy(glink->data, resp->data, sizeof(glink->data));

	complete(&glink->ack);
}

static int mca_adsp_glink_callback(void *priv, void *data, size_t len)
{
	struct pmic_glink_hdr *hdr = data;

	if (hdr->type == MCA_GLINK_MSG_TYPE_NOTIFY)
		mca_adsp_glink_handle_notification(priv, data);
	else
		mca_adsp_glink_handle_message(priv, data, len);

	return 0;
}

static void mca_adsp_glink_sync_work(struct work_struct *work)
{
	struct mca_adsp_glink_ops_node *node;

	list_for_each_entry(node, &g_mca_adsp_glink_ops_head, list) {
		if (node->ops->sync_cb)
			node->ops->sync_cb(node->data);
	}
}

static int mca_adsp_glink_probe(struct platform_device *pdev)
{
	struct pmic_glink_client_data client_data = { };
	struct mca_adsp_glink_data *mca_glink_data;
	int ret;

	mca_glink_data = devm_kzalloc(&pdev->dev, sizeof(*mca_glink_data), GFP_KERNEL);
	if (!mca_glink_data)
		return -ENOMEM;

	mca_glink_data->dev = &pdev->dev;
	mca_glink_data->prop_id = -1;
	mutex_init(&mca_glink_data->rw_lock);
	init_completion(&mca_glink_data->ack);
	mca_glink_data->state = PMIC_GLINK_STATE_UP;

	client_data.id = MCA_GLINK_MSG_OWNER;
	client_data.name = "mca_adap_glink";
	client_data.msg_cb = mca_adsp_glink_callback;
	client_data.priv = mca_glink_data;
	client_data.state_cb = mca_adsp_glink_state_cb;

	mca_glink_data->client = pmic_glink_register_client(mca_glink_data->dev, &client_data);
	if (IS_ERR(mca_glink_data->client)) {
		ret = PTR_ERR(mca_glink_data->client);
		if (ret != -EPROBE_DEFER)
			mca_log_err("Error in registering with pmic_glink %d\n", ret);
		return ret;
	}

	INIT_WORK(&mca_glink_data->sync_work, mca_adsp_glink_sync_work);
	platform_set_drvdata(pdev, mca_glink_data);
	g_mca_adsp_glink = mca_glink_data;
	mca_log_err("probe ok\n");

	return 0;
}

static void mca_adsp_glink_remove(struct platform_device *pdev)
{
}

static const struct of_device_id mca_adsp_match_table[] = {
	{ .compatible = "mca,adsp_glink" },
	{ },
};

static struct platform_driver mca_adsp_driver = {
	.driver = {
		.name = "mca_adsp_glink",
		.of_match_table = mca_adsp_match_table,
	},
	.probe = mca_adsp_glink_probe,
	.remove = mca_adsp_glink_remove,
};
module_platform_driver(mca_adsp_driver);

MODULE_DESCRIPTION("mca glink driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
