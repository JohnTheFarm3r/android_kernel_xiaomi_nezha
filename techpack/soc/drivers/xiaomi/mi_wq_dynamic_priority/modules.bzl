def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_wq_dynamic_priority",
        out = "mi_wq_dynamic_priority.ko",
        config = "CONFIG_MI_WQ_DYNAMIC_PRIORITY",
        srcs = [
            "drivers/xiaomi/mi_wq_dynamic_priority/mi_wq_dynamic_priority.c",
        ],
    )
