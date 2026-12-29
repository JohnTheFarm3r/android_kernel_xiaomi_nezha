def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/perf_limit",
        out = "perf_limit.ko",
        config = "CONFIG_PERF_LIMIT",
        srcs = [
            "drivers/xiaomi/perf_limit/perf_limit.c",
        ],
    )
