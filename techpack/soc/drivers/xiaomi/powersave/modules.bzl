def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/powersave",
        out = "powersave.ko",
        config = "CONFIG_MI_POWERSAVE",
        srcs = [
            "drivers/xiaomi/powersave/powersave.c",
        ],
    )
