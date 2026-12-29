// SPDX-License-Identifier: GPL-2.0-only
/*
 * Strategy class: the charging strategies register their event, status and
 * config callbacks per strategy type, other modules call them by type.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define MCA_STRATEGY_TYPE_MAX		11
#define MCA_STRATEGY_TYPE_BUCKCHG	0
#define MCA_STRATEGY_STATUS_PPS_100W	19

struct mca_strategy_func {
	int (*process_event)(int event, int value, void *data);
	int (*get_status)(int status, void *value, void *data);
	int (*set_config)(int config, int value, void *data);
	void *data;
};

static struct mca_strategy_func g_mca_stg_func[MCA_STRATEGY_TYPE_MAX];

int mca_strategy_func_get_status(int type, int status, void *value)
{
	struct mca_strategy_func *func;

	if (type < 0 || type >= MCA_STRATEGY_TYPE_MAX)
		return -1;

	func = &g_mca_stg_func[type];
	if (!func || !func->get_status)
		return -1;

	return func->get_status(status, value, func->data);
}
EXPORT_SYMBOL(mca_strategy_func_get_status);

int mca_strategy_func_process(unsigned int type, int event, int value)
{
	struct mca_strategy_func *func;

	if (type >= MCA_STRATEGY_TYPE_MAX)
		return -1;

	func = &g_mca_stg_func[type];
	if (!func || !func->process_event)
		return -1;

	return func->process_event(event, value, func->data);
}
EXPORT_SYMBOL(mca_strategy_func_process);

int mca_strategy_func_set_config(int type, int config, int value)
{
	struct mca_strategy_func *func;

	if (type < 0 || type >= MCA_STRATEGY_TYPE_MAX)
		return -1;

	func = &g_mca_stg_func[type];
	if (!func || !func->set_config)
		return -1;

	return func->set_config(config, value, func->data);
}
EXPORT_SYMBOL(mca_strategy_func_set_config);

bool mca_strategy_is_support_pps_100w(void)
{
	struct mca_strategy_func *func = &g_mca_stg_func[MCA_STRATEGY_TYPE_BUCKCHG];
	int support = 0;

	if (!func->get_status)
		return false;

	func->get_status(MCA_STRATEGY_STATUS_PPS_100W, &support, func->data);

	return support == 1;
}
EXPORT_SYMBOL(mca_strategy_is_support_pps_100w);

int mca_strategy_ops_register(unsigned int type,
			      int (*process_event)(int event, int value, void *data),
			      int (*get_status)(int status, void *value, void *data),
			      int (*set_config)(int config, int value, void *data),
			      void *data)
{
	if (type >= MCA_STRATEGY_TYPE_MAX)
		return -1;

	g_mca_stg_func[type].process_event = process_event;
	g_mca_stg_func[type].get_status = get_status;
	g_mca_stg_func[type].set_config = set_config;
	g_mca_stg_func[type].data = data;

	return 0;
}
EXPORT_SYMBOL(mca_strategy_ops_register);

static struct platform_driver mca_strategy_class_driver = {
	.driver = {
		.name = "mca_strategy_class",
	},
};
module_platform_driver(mca_strategy_class_driver);

MODULE_DESCRIPTION("mca strategy class");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL v2");
