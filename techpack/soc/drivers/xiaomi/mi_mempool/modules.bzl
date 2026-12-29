def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_mempool",
        out = "mi_mempool.ko",
        config = "CONFIG_MI_MEMPOOL",
        srcs = [
            "drivers/xiaomi/mi_mempool/mi_mempool.c",
        ],
    )
