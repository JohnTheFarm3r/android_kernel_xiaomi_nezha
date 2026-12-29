def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/hardwareinfo",
        out = "hardwareinfo.ko",
        config = "CONFIG_MI_HARDWARE_INFO",
        srcs = [
            "drivers/xiaomi/hardwareinfo/hardwareinfo.c",
        ],
        deps = [
            "drivers/soc/qcom/minidump",
        ],
    )
