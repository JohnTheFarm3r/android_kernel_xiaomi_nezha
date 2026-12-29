def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi-power",
        out = "mi-power.ko",
        config = "CONFIG_MI_POWER",
        srcs = [
            "drivers/xiaomi/mi-power/mi-power.c",
        ],
    )
