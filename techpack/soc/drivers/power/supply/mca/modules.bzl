def register_modules(registry):
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_log",
        out = "mca_log.ko",
        config = "CONFIG_XM_POWER_SUPPLY",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_log.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_event",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )

    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_sysfs",
        out = "mca_sysfs.ko",
        config = "CONFIG_XM_POWER_SUPPLY",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_sysfs.c",
        ],
    )

    registry.register(
        name = "drivers/power/supply/mca/mca_hardware_ic/subpmic/qcom_subpmic/mca_qcom_subpmic_proxy",
        out = "mca_qcom_subpmic_proxy.ko",
        config = "CONFIG_XM_POWER_SUPPLY",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_hardware_ic/subpmic/qcom_subpmic/mca_qcom_subpmic_proxy.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )

    registry.register(
        name = "drivers/power/supply/mca/mca_vbat_ovp_monitor",
        out = "mca_vbat_ovp_monitor.ko",
        config = "CONFIG_MCA_VBAT_OVP_MONITOR",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_vbat_ovp_monitor/mca_vbat_ovp_monitor.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_pd_auth",
        out = "mca_pd_auth.ko",
        config = "CONFIG_MCA_PD_AUTH",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_pd_auth/mca_pd_auth.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_lpd_detect",
        out = "mca_lpd_detect.ko",
        config = "CONFIG_MCA_LPD_DETECT",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_lpd_detect/mca_lpd_detect.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_connector_antiburn",
        out = "mca_connector_antiburn.ko",
        config = "CONFIG_MCA_CONNECTOR_ANTIBURN",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_connector_antiburn/mca_connector_antiburn.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_buckchg_jeita",
        out = "mca_buckchg_jeita.ko",
        config = "CONFIG_MCA_BUCKCHG_JEITA",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_buckchg_jeita/mca_buckchg_jeita.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_strategy_buckchg",
        out = "mca_strategy_buckchg.ko",
        config = "CONFIG_MCA_STRATEGY_BUCKCHG",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_strategy_buckchg/mca_strategy_buckchg.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_strategy_quickchg",
        out = "mca_strategy_quickchg.ko",
        config = "CONFIG_MCA_STRATEGY_QUICKCHG",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_strategy_quickchg/mca_strategy_quickchg.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_strategy_fg_comp",
        out = "mca_strategy_fg_comp.ko",
        config = "CONFIG_MCA_STRATEGY_FG_COMP",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_strategy_fg_comp/mca_strategy_fg.c",
            "drivers/power/supply/mca/mca_strategy_fg_comp/mca_soc_smooth.c",
            "drivers/power/supply/mca/mca_strategy_fg_comp/mca_battery_shutdown.c",
            "drivers/power/supply/mca/mca_strategy_fg_comp/mca_battery_safe.c",
            "drivers/power/supply/mca/mca_strategy_fg_comp/mca_strategy_fg.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_smart_charge",
        out = "mca_smart_charge.ko",
        config = "CONFIG_MCA_SMART_CHARGE",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_smart_charge/mca_smart_charge.c",
            "drivers/power/supply/mca/mca_smart_charge/mca_smart_charge.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_quick_wireless",
        out = "mca_quick_wireless.ko",
        config = "CONFIG_MCA_QUICK_WIRELESS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_quick_wireless/mca_quick_wireless.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_basic_wireless",
        out = "mca_basic_wireless.ko",
        config = "CONFIG_MCA_BASIC_WIRELESS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_basic_wireless/mca_basic_wireless.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_wireless_revchg",
        out = "mca_wireless_revchg.ko",
        config = "CONFIG_MCA_WIRELESS_REVCHG",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_wireless_revchg/mca_wireless_revchg.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_charger_thermal",
        out = "mca_charger_thermal.ko",
        config = "CONFIG_MCA_CHARGER_THERMAL",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_charger_thermal/mca_charger_thermal.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_qcom_sysfs",
        out = "mca_qcom_sysfs.ko",
        config = "CONFIG_MCA_QCOM_SYSFS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_qcom_sysfs/mca_qcom_sysfs.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_path_control",
        out = "mca_path_control.ko",
        config = "CONFIG_MCA_PATH_CONTROL",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_path_control/mca_path_control.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_business_battery_comp",
        out = "mca_business_battery_comp.ko",
        config = "CONFIG_MCA_BUSINESS_BATTERY_COMP",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_business_battery_comp/mca_business_battery_comp.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_qcom_panel",
        out = "mca_qcom_panel.ko",
        config = "CONFIG_MCA_QCOM_PANEL",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_qcom_panel/mca_qcom_panel.c",
        ],
        deps = [
            "drivers/soc/qcom/panel_event_notifier",
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_business_charger_comp",
        out = "mca_business_charger_comp.ko",
        config = "CONFIG_MCA_BUSINESS_CHARGER_COMP",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_business_charger_comp/mca_business_charger_comp.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_workqueue",
        out = "mca_workqueue.ko",
        config = "CONFIG_MCA_WORKQUEUE",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_workqueue/mca_workqueue.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_qcom_smem",
        out = "mca_qcom_smem.ko",
        config = "CONFIG_MCA_QCOM_SMEM",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_qcom_smem/mca_qcom_smem.c",
        ],
        deps = [
            "drivers/soc/qcom/smem",
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_charge_interface",
        out = "mca_charge_interface.ko",
        config = "CONFIG_MCA_CHARGE_INTERFACE",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_charge_interface/mca_charge_interface.c",
            "drivers/power/supply/mca/mca_charge_interface/mca_charge_interface.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_bmd",
        out = "mca_bmd.ko",
        config = "CONFIG_MCA_BMD",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_bmd/mca_bmd.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_shared_memory/charger_partition",
        out = "charger_partition.ko",
        config = "CONFIG_MCA_CHARGER_PARTITION",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_shared_memory/charger_partition.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_voter",
        out = "mca_voter.ko",
        config = "CONFIG_MCA_VOTER",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_voter.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_event",
        out = "mca_event.ko",
        config = "CONFIG_MCA_EVENT",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_event.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_hwid",
        out = "mca_hwid.ko",
        config = "CONFIG_MCA_HWID",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_hwid.c",
            "drivers/misc/hwid/hwid.h",
        ],
        deps = [
            "drivers/misc/hwid",
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_charge_mievent",
        out = "mca_charge_mievent.ko",
        config = "CONFIG_MCA_CHARGE_MIEVENT",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_charge_mievent.c",
        ],
        deps = [
            "drivers/misc/miev",
            "drivers/power/supply/mca/mca_common/mca_event",
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_parse_dts",
        out = "mca_parse_dts.ko",
        config = "CONFIG_MCA_PARSE_DTS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_parse_dts.c",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_fg_ic_ops",
        out = "mca_platform_fg_ic_ops.ko",
        config = "CONFIG_MCA_PLATFORM_FG_IC_OPS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_fg_ic_ops/mca_platform_fg_ic_ops.c",
            "drivers/power/supply/mca/mca_platform_fg_ic_ops/mca_platform_fg_ic_ops.h",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_strategy_fg_class",
        out = "mca_strategy_fg_class.ko",
        config = "CONFIG_MCA_STRATEGY_FG_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_strategy_fg_class/mca_strategy_fg_class.c",
            "drivers/power/supply/mca/mca_strategy_fg_class/mca_strategy_fg_class.h",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_protocol_class",
        out = "mca_protocol_class.ko",
        config = "CONFIG_MCA_PROTOCOL_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_protocol_class/mca_protocol_class.c",
            "drivers/power/supply/mca/mca_protocol_class/mca_protocol_class.h",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_protocol_qc_class",
        out = "mca_protocol_qc_class.ko",
        config = "CONFIG_MCA_PROTOCOL_QC_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_protocol_qc_class/mca_protocol_qc_class.c",
            "drivers/power/supply/mca/mca_protocol_qc_class/mca_protocol_qc_class.h",
            "drivers/power/supply/mca/mca_protocol_class/mca_protocol_class.h",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_bc12_class",
        out = "mca_platform_bc12_class.ko",
        config = "CONFIG_MCA_PLATFORM_BC12_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_bc12_class/mca_platform_bc12_class.c",
            "drivers/power/supply/mca/mca_platform_bc12_class/mca_platform_bc12_class.h",
            "drivers/power/supply/mca/mca_protocol_class/mca_protocol_class.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_protocol_pd_class",
        out = "mca_protocol_pd_class.ko",
        config = "CONFIG_MCA_PROTOCOL_PD_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_protocol_pd_class/mca_protocol_pd_class.c",
            "drivers/power/supply/mca/mca_protocol_pd_class/mca_protocol_pd_class.h",
            "drivers/power/supply/mca/mca_protocol_class/mca_protocol_class.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_event",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_buckchg_class",
        out = "mca_platform_buckchg_class.ko",
        config = "CONFIG_MCA_PLATFORM_BUCKCHG_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_buckchg_class/mca_platform_buckchg_class.c",
            "drivers/power/supply/mca/mca_platform_buckchg_class/mca_platform_buckchg_class.h",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_cp_class",
        out = "mca_platform_cp_class.ko",
        config = "CONFIG_MCA_PLATFORM_CP_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_cp_class/mca_platform_cp_class.c",
            "drivers/power/supply/mca/mca_platform_cp_class/mca_platform_cp_class.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
            "drivers/power/supply/mca/mca_common/mca_parse_dts",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_strategy_class",
        out = "mca_strategy_class.ko",
        config = "CONFIG_MCA_STRATEGY_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_strategy_class/mca_strategy_class.c",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_loadsw_class",
        out = "mca_platform_loadsw_class.ko",
        config = "CONFIG_MCA_PLATFORM_LOADSW_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_loadsw_class/mca_platform_loadsw_class.c",
            "drivers/power/supply/mca/mca_platform_loadsw_class/mca_platform_loadsw_class.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
            "drivers/power/supply/mca/mca_common/mca_parse_dts",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_common/mca_adsp_glink",
        out = "mca_adsp_glink.ko",
        config = "CONFIG_MCA_ADSP_GLINK",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_common/mca_adsp_glink.c",
        ],
        deps = [
            "drivers/soc/qcom/qti_pmic_glink",
            "drivers/power/supply/mca/mca_common/mca_log",
        ],
    )
    registry.register(
        name = "drivers/power/supply/mca/mca_platform_wireless_class",
        out = "mca_platform_wireless_class.ko",
        config = "CONFIG_MCA_PLATFORM_WIRELESS_CLASS",
        srcs = [
            # do not sort
            "drivers/power/supply/mca/mca_platform_wireless_class/mca_platform_wireless_class.c",
            "drivers/power/supply/mca/mca_platform_wireless_class/mca_platform_wireless_class.h",
        ],
        deps = [
            "drivers/power/supply/mca/mca_common/mca_log",
            "drivers/power/supply/mca/mca_common/mca_parse_dts",
            "drivers/power/supply/mca/mca_common/mca_sysfs",
        ],
    )
