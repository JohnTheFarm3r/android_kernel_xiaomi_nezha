def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/dynamic_readahead",
        out = "dynamic_readahead.ko",
        config = "CONFIG_MI_DYNAMIC_READAHEAD",
        srcs = [
            "drivers/xiaomi/dynamic_readahead/dynamic_readahead.c",
        ],
    )
