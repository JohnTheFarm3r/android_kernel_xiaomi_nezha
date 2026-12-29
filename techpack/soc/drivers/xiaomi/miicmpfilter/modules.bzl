def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/miicmpfilter",
        out = "miicmpfilter.ko",
        config = "CONFIG_MI_ICMP_FILTER",
        srcs = [
            "drivers/xiaomi/miicmpfilter/miicmpfilter.c",
        ],
    )
