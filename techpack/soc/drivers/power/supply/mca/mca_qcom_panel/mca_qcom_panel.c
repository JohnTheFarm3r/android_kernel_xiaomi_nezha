// SPDX-License-Identifier: GPL-2.0-only
/*
 * Forwards primary panel blank and HBM events to the mca event chain.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <drm/drm_panel.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_panel"

#define MCA_EVENT_TYPE_PANEL		7
#define MCA_EVENT_PANEL_SCREEN_STATE	65
#define MCA_EVENT_PANEL_HBM_STATE	66

#define MCA_PANEL_REGISTER_DELAY_MS	5000
#define MCA_PANEL_REGISTER_RETRIES	3

extern int mca_event_block_notify(int type, int event, void *data) __weak;

struct mca_panel_info {
	struct device *dev;
	struct delayed_work panel_notify_register_work;
	void *notifier_cookie;
	int screen_state;
	int hbm_state;
};

static void mca_panel_event_notifier_callback(enum panel_event_notifier_tag tag,
					      struct panel_event_notification *notification,
					      void *data)
{
	struct mca_panel_info *info = data;

	if (!notification) {
		mca_log_debug("Invalid panel notification\n");
		return;
	}

	mca_log_info("panel event received, type: %d\n", notification->notif_type);

	switch (notification->notif_type) {
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_UNBLANK:
		info->screen_state = notification->notif_type != DRM_PANEL_EVENT_BLANK;
		mca_event_block_notify(MCA_EVENT_TYPE_PANEL, MCA_EVENT_PANEL_SCREEN_STATE,
				       &info->screen_state);
		break;
	case DRM_PANEL_EVENT_HBM_ON:
	case DRM_PANEL_EVENT_HBM_OFF:
		info->hbm_state = notification->notif_type == DRM_PANEL_EVENT_HBM_ON;
		mca_event_block_notify(MCA_EVENT_TYPE_PANEL, MCA_EVENT_PANEL_HBM_STATE,
				       &info->hbm_state);
		break;
	default:
		mca_log_debug("Ignore panel event: %d\n", notification->notif_type);
		break;
	}
}

static void mca_panel_register_panel_notifier(struct mca_panel_info *info)
{
	struct drm_panel *panel = NULL;
	struct device_node *np;
	struct of_phandle_args args;
	void *cookie;
	int count, i;

	np = of_find_node_by_name(NULL, "charge-screen");
	if (!np) {
		mca_log_err("ERROR: Cannot find node with panel!\n");
		return;
	}

	count = of_count_phandle_with_args(np, "panel", NULL);
	for (i = 0; i < count; i++) {
		memset(&args, 0, sizeof(args));
		if (of_parse_phandle_with_args(np, "panel", NULL, i, &args) || !args.np)
			goto out;

		panel = of_drm_find_panel(args.np);
		if (!IS_ERR(panel))
			break;
	}

	if (i == count && PTR_ERR(panel) == -EPROBE_DEFER)
		goto out;

	if (IS_ERR_OR_NULL(panel)) {
		mca_log_err("Failed to find active panel, rc=%ld\n", PTR_ERR(panel));
		goto out;
	}

	cookie = panel_event_notifier_register(PANEL_EVENT_NOTIFICATION_PRIMARY,
					       PANEL_EVENT_NOTIFIER_CLIENT_BATTERY_CHARGER,
					       panel, mca_panel_event_notifier_callback, info);
	if (IS_ERR(cookie)) {
		mca_log_err("Failed to register panel event notifier, rc=%ld\n", PTR_ERR(cookie));
		goto out;
	}

	mca_log_err("register panel notifier successful\n");
	info->notifier_cookie = cookie;
out:
	of_node_put(np);
}

static void mca_panel_register_panel_notifier_work(struct work_struct *work)
{
	static int retry_count = MCA_PANEL_REGISTER_RETRIES;
	struct mca_panel_info *info = container_of(to_delayed_work(work), struct mca_panel_info,
						   panel_notify_register_work);

	mca_panel_register_panel_notifier(info);

	if (retry_count-- && !info->notifier_cookie) {
		mca_log_err("retry register panel notifier, retry_count = %d\n", retry_count);
		schedule_delayed_work(&info->panel_notify_register_work,
				      msecs_to_jiffies(MCA_PANEL_REGISTER_DELAY_MS));
	}
}

static int mca_panel_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct mca_panel_info *info;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	INIT_DELAYED_WORK(&info->panel_notify_register_work,
			  mca_panel_register_panel_notifier_work);
	schedule_delayed_work(&info->panel_notify_register_work,
			      msecs_to_jiffies(MCA_PANEL_REGISTER_DELAY_MS));

	mca_log_err("probe OK\n");

	return 0;
}

static void mca_panel_remove(struct platform_device *pdev)
{
	struct mca_panel_info *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->panel_notify_register_work);
	if (!IS_ERR_OR_NULL(info->notifier_cookie))
		panel_event_notifier_unregister(info->notifier_cookie);
}

static const struct of_device_id mca_panel_match_table[] = {
	{ .compatible = "mca,mca_panel" },
	{ }
};
MODULE_DEVICE_TABLE(of, mca_panel_match_table);

static struct platform_driver mca_panel_driver = {
	.driver = {
		.name = "mca_panel",
		.of_match_table = mca_panel_match_table,
	},
	.probe = mca_panel_probe,
	.remove = mca_panel_remove,
};
module_platform_driver(mca_panel_driver);

MODULE_DESCRIPTION("Xiaomi mca panel event forwarding");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
MODULE_LICENSE("GPL");
