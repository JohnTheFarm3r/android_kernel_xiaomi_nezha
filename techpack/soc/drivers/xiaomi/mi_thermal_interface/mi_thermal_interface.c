// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "mi_thermal_interface: " fmt

#include <linux/cpufreq.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm_qos.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include <drm/drm_panel.h>

#include "drivers/thermal/thermal_core.h"

/*
 * Provided by the charging stack (mca_event, mca_smart_charge), which has no
 * source in this tree and is loaded in the first stage, before this module.
 * Weak only so the build accepts the references without a symbol version.
 * They are called directly: taking their address would need GOT relocations,
 * which the module loader does not handle.
 */
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_smartchg_set_scene(int scene) __weak;

#define MCA_EVENT_TYPE_THERMAL		6
#define MCA_EVENT_BOARD_TEMP		63
#define THERMAL_MESSAGE_DEVT		72
#define SCREEN_CHECK_DELAY		(5 * HZ)

struct cpu_limit {
	unsigned int cpu;
	unsigned int cur_level;
	unsigned int max_level;
	unsigned int *table;
	struct cpufreq_policy *policy;
	struct list_head node;
	struct freq_qos_request qos_req;
};

struct mi_thermal_device {
	struct device *dev;
	const struct class *class;
	struct attribute_group group;
};

static LIST_HEAD(cpufreq_dev_list);
static DEFINE_MUTEX(cpufreq_list_lock);

static struct workqueue_struct *screen_state_wq;
static struct delayed_work screen_state_dw;
static int screen_state_retry = 10;
static struct drm_panel *prim_panel;
static void *cookie;
static bool screen_light;
static bool screen_state;
static int screen_last_status;

static struct work_struct usb_online_wk;
static struct notifier_block usb_nb;
static int usb_online;

static struct mi_thermal_device mi_thermal_dev;
static struct mi_thermal_device mi_powersave_dev;
static const char *board_sensor;

static int temp_state;
static int switch_mode = -1;
static int balance_mode;
static int modem_limit;
static int wifi_limit;
static int flash_state;
static int torch_level;
static int torch_real_level = -1;
static int thermal_max_brightness;
static int display_therm_temp;
static int voice_limit;
static int super_hdr;
static int cloud_game;
static int dynamic_tj;
static int market_download_limit;
static int board_sensor_temp_comp;
static int poor_modem_limit;
static int cpu_nolimit_temp;
static int ntn_limit;
static int modem_level;
static int special_cpu_limit = 10;
static int temp_aware = 10;
static int boot_complete;
static int charger_mode = -1;
static int powersave_mode = -1;
static int power_level = -1;

static char boost_buf[128];
static char board_sensor_temp[128];
static char board_sensor_second_temp[128];
static char board_sensor_other_temp[128];
static char ambient_sensor_temp[128];
static char board_sensor_charge_temp[128];
static char mi_thermal_qos_level[128];

static void notify_board_temp(int temp)
{
	mca_event_block_notify(MCA_EVENT_TYPE_THERMAL, MCA_EVENT_BOARD_TEMP, &temp);
}

#define THERMAL_INT_ATTR(_name, _var, _mode)					\
static ssize_t _name##_show(struct device *dev,				\
			    struct device_attribute *attr, char *buf)		\
{										\
	return snprintf(buf, PAGE_SIZE, "%d\n", _var);				\
}										\
static ssize_t _name##_store(struct device *dev,				\
			     struct device_attribute *attr,			\
			     const char *buf, size_t len)			\
{										\
	_var = simple_strtol(buf, NULL, 10);					\
	return len;								\
}										\
static DEVICE_ATTR(_name, _mode, _name##_show, _name##_store)

#define THERMAL_STR_ATTR(_name, _buf)						\
static ssize_t _name##_show(struct device *dev,				\
			    struct device_attribute *attr, char *buf)		\
{										\
	return snprintf(buf, PAGE_SIZE, "%s", _buf);				\
}										\
static ssize_t _name##_store(struct device *dev,				\
			     struct device_attribute *attr,			\
			     const char *buf, size_t len)			\
{										\
	snprintf(_buf, sizeof(_buf), "%s", buf);				\
	return len;								\
}										\
static DEVICE_ATTR(_name, 0664, _name##_show, _name##_store)

THERMAL_INT_ATTR(temp_state, temp_state, 0664);
THERMAL_INT_ATTR(balance_mode, balance_mode, 0664);
THERMAL_INT_ATTR(modem_limit, modem_limit, 0664);
THERMAL_INT_ATTR(wifi_limit, wifi_limit, 0664);
THERMAL_INT_ATTR(flash_state, flash_state, 0664);
THERMAL_INT_ATTR(torch_level, torch_level, 0664);
THERMAL_INT_ATTR(torch_real_level, torch_real_level, 0664);
THERMAL_INT_ATTR(thermal_max_brightness, thermal_max_brightness, 0664);
THERMAL_INT_ATTR(display_therm_temp, display_therm_temp, 0664);
THERMAL_INT_ATTR(voice_limit, voice_limit, 0664);
THERMAL_INT_ATTR(super_hdr, super_hdr, 0664);
THERMAL_INT_ATTR(cloud_game, cloud_game, 0664);
THERMAL_INT_ATTR(dynamic_tj, dynamic_tj, 0664);
THERMAL_INT_ATTR(market_download_limit, market_download_limit, 0664);
THERMAL_INT_ATTR(board_sensor_temp_comp, board_sensor_temp_comp, 0664);
THERMAL_INT_ATTR(poor_modem_limit, poor_modem_limit, 0664);
THERMAL_INT_ATTR(cpu_nolimit_temp, cpu_nolimit_temp, 0664);
THERMAL_INT_ATTR(ntn_limit, ntn_limit, 0664);
THERMAL_INT_ATTR(modem_level, modem_level, 0664);
THERMAL_INT_ATTR(special_cpu_limit, special_cpu_limit, 0664);
THERMAL_INT_ATTR(temp_aware, temp_aware, 0664);
THERMAL_INT_ATTR(boot_complete, boot_complete, 0664);
THERMAL_INT_ATTR(charger_temp, charger_mode, 0664);
THERMAL_INT_ATTR(powersave_mode, powersave_mode, 0664);
THERMAL_INT_ATTR(power_level, power_level, 0664);

THERMAL_STR_ATTR(board_sensor_second_temp, board_sensor_second_temp);
THERMAL_STR_ATTR(board_sensor_other_temp, board_sensor_other_temp);
THERMAL_STR_ATTR(ambient_sensor_temp, ambient_sensor_temp);
THERMAL_STR_ATTR(board_sensor_charge_temp, board_sensor_charge_temp);

static ssize_t boost_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", boost_buf);
}

static ssize_t boost_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t len)
{
	snprintf(boost_buf, sizeof(boost_buf), "%s", buf);
	return len;
}
static DEVICE_ATTR(boost, 0644, boost_show, boost_store);

static ssize_t sconfig_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", switch_mode);
}

static ssize_t sconfig_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t len)
{
	switch_mode = simple_strtol(buf, NULL, 10);
	mca_smartchg_set_scene(switch_mode);
	return len;
}
static DEVICE_ATTR(sconfig, 0664, sconfig_show, sconfig_store);

static ssize_t board_sensor_temp_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", board_sensor_temp);
}

static ssize_t board_sensor_temp_store(struct device *dev,
				       struct device_attribute *attr,
				       const char *buf, size_t len)
{
	snprintf(board_sensor_temp, sizeof(board_sensor_temp), "%s", buf);
	notify_board_temp(simple_strtol(buf, NULL, 10));
	return len;
}
static DEVICE_ATTR(board_sensor_temp, 0664, board_sensor_temp_show,
		   board_sensor_temp_store);

/* The stock module also forwards this value as the board temperature. */
static ssize_t mi_thermal_qos_level_show(struct device *dev,
					 struct device_attribute *attr,
					 char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%s", mi_thermal_qos_level);
}

static ssize_t mi_thermal_qos_level_store(struct device *dev,
					  struct device_attribute *attr,
					  const char *buf, size_t len)
{
	snprintf(mi_thermal_qos_level, sizeof(mi_thermal_qos_level), "%s", buf);
	notify_board_temp(simple_strtol(buf, NULL, 10));
	return len;
}
static DEVICE_ATTR(mi_thermal_qos_level, 0664, mi_thermal_qos_level_show,
		   mi_thermal_qos_level_store);

static ssize_t cpu_limits_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return 0;
}

static ssize_t cpu_limits_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t len)
{
	struct cpu_limit *cl;
	unsigned int cpu, max, level;

	if (sscanf(buf, "cpu%u %u", &cpu, &max) != 2) {
		pr_err("input param error, can not prase param\n");
		return -EINVAL;
	}

	list_for_each_entry(cl, &cpufreq_dev_list, node) {
		if (cl->cpu != cpu)
			continue;

		for (level = 0; level <= cl->max_level; level++)
			if (cl->table[level] <= max)
				break;
		if (level > cl->max_level)
			break;

		if (cl->cur_level != level) {
			cl->cur_level = level;
			freq_qos_update_request(&cl->qos_req, cl->table[level]);
		}
		break;
	}

	return len;
}
static DEVICE_ATTR(cpu_limits, 0664, cpu_limits_show, cpu_limits_store);

static ssize_t screen_state_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", screen_state);
}
static DEVICE_ATTR(screen_state, 0664, screen_state_show, NULL);

static ssize_t board_sensor_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	if (!board_sensor)
		board_sensor = "invalid";
	return snprintf(buf, PAGE_SIZE, "%s", board_sensor);
}
static DEVICE_ATTR(board_sensor, 0664, board_sensor_show, NULL);

static ssize_t ambient_sensor_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "ABT-SENSOR");
}
static DEVICE_ATTR(ambient_sensor, 0664, ambient_sensor_show, NULL);

static ssize_t usb_online_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", usb_online);
}
static DEVICE_ATTR(usb_online, 0664, usb_online_show, NULL);

static struct attribute *mi_thermal_dev_attrs[] = {
	&dev_attr_temp_state.attr,
	&dev_attr_cpu_limits.attr,
	&dev_attr_sconfig.attr,
	&dev_attr_screen_state.attr,
	&dev_attr_boost.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_board_sensor_second_temp.attr,
	&dev_attr_board_sensor_other_temp.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_modem_limit.attr,
	&dev_attr_wifi_limit.attr,
	&dev_attr_flash_state.attr,
	&dev_attr_torch_level.attr,
	&dev_attr_torch_real_level.attr,
	&dev_attr_thermal_max_brightness.attr,
	&dev_attr_display_therm_temp.attr,
	&dev_attr_voice_limit.attr,
	&dev_attr_super_hdr.attr,
	&dev_attr_cloud_game.attr,
	&dev_attr_dynamic_tj.attr,
	&dev_attr_market_download_limit.attr,
	&dev_attr_board_sensor_temp_comp.attr,
	&dev_attr_poor_modem_limit.attr,
	&dev_attr_cpu_nolimit_temp.attr,
	&dev_attr_ntn_limit.attr,
	&dev_attr_modem_level.attr,
	&dev_attr_special_cpu_limit.attr,
	&dev_attr_temp_aware.attr,
	&dev_attr_ambient_sensor.attr,
	&dev_attr_ambient_sensor_temp.attr,
	&dev_attr_boot_complete.attr,
	&dev_attr_board_sensor_charge_temp.attr,
	&dev_attr_charger_temp.attr,
	&dev_attr_usb_online.attr,
	&dev_attr_mi_thermal_qos_level.attr,
	NULL,
};

static struct attribute *mi_powersave_dev_attrs[] = {
	&dev_attr_powersave_mode.attr,
	&dev_attr_power_level.attr,
	NULL,
};

static void screen_state_for_thermal_callback(enum panel_event_notifier_tag tag,
		struct panel_event_notification *notification, void *data)
{
	if (!notification) {
		pr_err("%s:Invalid notification\n", __func__);
		return;
	}

	if (notification->notif_data.early_trigger)
		return;

	if (tag == PANEL_EVENT_NOTIFICATION_PRIMARY) {
		switch (notification->notif_type) {
		case DRM_PANEL_EVENT_BLANK:
		case DRM_PANEL_EVENT_BLANK_LP:
			screen_light = false;
			break;
		case DRM_PANEL_EVENT_UNBLANK:
			screen_light = true;
			break;
		default:
			return;
		}
	}

	screen_state = screen_light;
	if (screen_last_status != screen_state) {
		sysfs_notify(&mi_thermal_dev.dev->kobj, NULL, "screen_state");
		screen_last_status = screen_state;
	}
}

static void screen_state_check(struct work_struct *work)
{
	struct device_node *node;
	struct of_phandle_args args;
	struct drm_panel *panel;
	int count, i;

	node = of_find_node_by_name(NULL, "thermal-screen");
	if (!node) {
		pr_err("%s ERROR: Cannot find node with panel!", __func__);
		return;
	}

	count = of_count_phandle_with_args(node, "panel", NULL);
	for (i = 0; i < count; i++) {
		memset(&args, 0, sizeof(args));
		if (of_parse_phandle_with_args(node, "panel", NULL, i, &args))
			args.np = NULL;
		panel = of_drm_find_panel(args.np);
		if (!IS_ERR(panel)) {
			prim_panel = panel;
			break;
		}
		prim_panel = NULL;
	}

	if (!prim_panel) {
		if (screen_state_retry > 0) {
			pr_err("%s:prim_panel is NULL Failed to register for panel events\n",
			       __func__);
			screen_state_retry--;
			queue_delayed_work(screen_state_wq, &screen_state_dw,
					   SCREEN_CHECK_DELAY);
		}
		return;
	}

	if (!cookie) {
		cookie = panel_event_notifier_register(PANEL_EVENT_NOTIFICATION_PRIMARY,
				PANEL_EVENT_NOTIFIER_CLIENT_THERMAL, prim_panel,
				screen_state_for_thermal_callback, NULL);
		if (IS_ERR(cookie))
			pr_err("%s:Failed to register for prim_panel events\n",
			       __func__);
	}
}

static void usb_online_work(struct work_struct *work)
{
	static struct power_supply *usb_psy;
	union power_supply_propval val = {0};
	int ret;

	if (!usb_psy) {
		usb_psy = power_supply_get_by_name("usb");
		if (!usb_psy)
			return;
	}

	ret = power_supply_get_property(usb_psy, POWER_SUPPLY_PROP_ONLINE, &val);
	if (ret) {
		pr_err("usb online read error:%d\n", ret);
		return;
	}

	usb_online = val.intval;
	if (mi_thermal_dev.dev)
		sysfs_notify(&mi_thermal_dev.dev->kobj, NULL, "usb_online");
}

static int usb_online_callback(struct notifier_block *nb, unsigned long event,
			       void *data)
{
	struct power_supply *psy = data;

	if (!strcmp(psy->desc->name, "usb"))
		queue_work(system_wq, &usb_online_wk);

	return NOTIFY_OK;
}

/*
 * One entry per possible CPU, each holding a FREQ_QOS_MAX request on its
 * policy. The table lists the distinct frequencies from highest to lowest;
 * writing "cpu<N> <freq>" to cpu_limits caps the policy whose first CPU is N
 * at the highest frequency not above <freq>.
 */
static void cpu_thermal_init(void)
{
	struct cpufreq_frequency_table *pos;
	struct cpufreq_policy *policy;
	struct cpu_limit *cl;
	unsigned int cpu, count, level, prev, freq;

	for_each_possible_cpu(cpu) {
		policy = cpufreq_cpu_get(cpu);
		if (!policy) {
			pr_err("%s: cpufreq policy not found for cpu%d\n",
			       __func__, cpu);
			return;
		}
		pr_err("%s cpu=%d\n", __func__, cpu);

		if (!policy->freq_table)
			return;

		count = 0;
		cpufreq_for_each_valid_entry(pos, policy->freq_table)
			count++;
		if (!count)
			return;

		cl = kzalloc(sizeof(*cl), GFP_KERNEL);
		if (!cl)
			return;
		cl->policy = policy;
		cl->max_level = count - 1;
		cl->cpu = policy->cpu;
		cl->table = kmalloc_array(count, sizeof(*cl->table), GFP_KERNEL);
		if (!cl->table) {
			kfree(cl);
			return;
		}

		freq = UINT_MAX;
		for (level = 0; level <= cl->max_level; level++) {
			prev = freq;
			freq = 0;
			cpufreq_for_each_valid_entry(pos, policy->freq_table)
				if (pos->frequency < prev && pos->frequency > freq)
					freq = pos->frequency;
			cl->table[level] = freq;
			if (!freq)
				pr_warn("%s: table has duplicate entries\n",
					__func__);
		}

		if (freq_qos_add_request(&policy->constraints, &cl->qos_req,
					 FREQ_QOS_MAX, cl->table[0]) < 0) {
			kfree(cl->table);
			kfree(cl);
			pr_err("%s: Failed to add freq constraint\n", __func__);
			return;
		}

		mutex_lock(&cpufreq_list_lock);
		list_add(&cl->node, &cpufreq_dev_list);
		mutex_unlock(&cpufreq_list_lock);
	}
}

static void create_node(struct mi_thermal_device *mdev, const char *name,
			struct attribute **attrs)
{
	struct thermal_zone_device *tz;
	int ret;

	tz = thermal_zone_get_zone_by_name("cpu-0-2-0");
	if (IS_ERR(tz)) {
		pr_err("Unable to create_thermal_message_node\n");
		return;
	}
	if (mdev->class)
		return;

	mdev->class = tz->device.class;
	mdev->dev = device_create(mdev->class, NULL, THERMAL_MESSAGE_DEVT, NULL,
				  "%s", name);
	if (!mdev->dev) {
		pr_err("%s create device dev err\n", name);
		return;
	}

	mdev->group.attrs = attrs;
	ret = sysfs_create_group(&mdev->dev->kobj, &mdev->group);
	if (ret)
		pr_err("%s ERROR: Cannot create sysfs structure!:%d\n", name, ret);
}

static void destroy_node(struct mi_thermal_device *mdev)
{
	if (mdev->dev)
		sysfs_remove_group(&mdev->dev->kobj, &mdev->group);
	if (mdev->class) {
		device_destroy(mdev->class, THERMAL_MESSAGE_DEVT);
		mdev->class = NULL;
	}
}

static int __init mi_thermal_interface_init(void)
{
	struct device_node *np;
	int ret;

	screen_state_wq = create_singlethread_workqueue("screen_state_wq");
	if (screen_state_wq) {
		INIT_DELAYED_WORK(&screen_state_dw, screen_state_check);
		queue_delayed_work(screen_state_wq, &screen_state_dw,
				   SCREEN_CHECK_DELAY);
	}

	cpu_thermal_init();

	np = of_find_node_by_name(NULL, "thermal-message");
	if (!np || of_property_read_string(np, "board-sensor", &board_sensor))
		pr_err("Can not parse thermal message node\n");
	else
		pr_info("board sensor: %s\n", board_sensor);
	create_node(&mi_thermal_dev, "thermal_message", mi_thermal_dev_attrs);

	if (!of_find_node_by_name(NULL, "power_save"))
		pr_err("Can not parse mi_powersave node\n");
	create_node(&mi_powersave_dev, "power_save", mi_powersave_dev_attrs);

	INIT_WORK(&usb_online_wk, usb_online_work);
	usb_nb.notifier_call = usb_online_callback;
	ret = power_supply_reg_notifier(&usb_nb);
	if (ret < 0)
		pr_err("usb online notifier registration error. return: %d\n", ret);

	return 0;
}

static void __exit mi_thermal_interface_exit(void)
{
	struct cpu_limit *cl, *tmp;

	power_supply_unreg_notifier(&usb_nb);
	cancel_work_sync(&usb_online_wk);

	if (screen_state_wq) {
		cancel_delayed_work_sync(&screen_state_dw);
		destroy_workqueue(screen_state_wq);
	}

	if (prim_panel && !IS_ERR(cookie))
		panel_event_notifier_unregister(cookie);

	destroy_node(&mi_thermal_dev);
	destroy_node(&mi_powersave_dev);

	list_for_each_entry_safe(cl, tmp, &cpufreq_dev_list, node) {
		freq_qos_remove_request(&cl->qos_req);
		list_del(&cl->node);
		kfree(cl->table);
		kfree(cl);
	}
}

module_init(mi_thermal_interface_init);
module_exit(mi_thermal_interface_exit);
MODULE_DESCRIPTION("Xiaomi thermal control  interface");
MODULE_LICENSE("GPL");
