def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_wmark",
        out = "mi_wmark.ko",
        config = "CONFIG_MI_WMARK",
        srcs = [
            "drivers/xiaomi/mi_wmark/mi_wmark.c",
        ],
    )
