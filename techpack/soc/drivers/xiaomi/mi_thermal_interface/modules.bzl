def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_thermal_interface",
        out = "mi_thermal_interface.ko",
        config = "CONFIG_MI_THERMAL_INTERFACE",
        srcs = [
            "drivers/xiaomi/mi_thermal_interface/mi_thermal_interface.c",
        ],
        deps = [
            "drivers/soc/qcom/panel_event_notifier",
        ],
    )
