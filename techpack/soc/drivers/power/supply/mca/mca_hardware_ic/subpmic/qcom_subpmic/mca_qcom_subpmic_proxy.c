// SPDX-License-Identifier: GPL-2.0-only
/* Link-time stand-in for the prebuilt mca_qcom_subpmic_proxy module. Not installed on the device. */
#include <linux/module.h>
#include <linux/soc/qcom/battery_charger.h>

int qti_battery_charger_get_prop(const char *name,
				enum battery_charger_prop prop_id, int *val)
{
	return -ENODEV;
}
EXPORT_SYMBOL(qti_battery_charger_get_prop);

MODULE_DESCRIPTION("mca_qcom_subpmic_proxy interface");
MODULE_LICENSE("GPL");
