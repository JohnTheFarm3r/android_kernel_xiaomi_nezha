def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/et5907mv-regulator",
        out = "et5907mv-regulator.ko",
        config = "CONFIG_ET5907MV_REGULATOR",
        srcs = [
            "drivers/xiaomi/et5907mv-regulator/et5907mv-regulator.c",
        ],
    )
