def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/rss_monitor",
        out = "rss_monitor.ko",
        config = "CONFIG_MI_RSS_MONITOR",
        srcs = [
            "drivers/xiaomi/rss_monitor/rss_monitor.c",
        ],
    )
