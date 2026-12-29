def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_reclaim",
        out = "mi_reclaim.ko",
        config = "CONFIG_MI_RECLAIM",
        srcs = [
            "drivers/xiaomi/mi_reclaim/mi_reclaim.c",
        ],
    )
