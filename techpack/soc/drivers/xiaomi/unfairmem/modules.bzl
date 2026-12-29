def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/unfairmem",
        out = "unfairmem.ko",
        config = "CONFIG_MI_UNFAIRMEM",
        srcs = [
            "drivers/xiaomi/unfairmem/unfairmem.c",
        ],
    )
