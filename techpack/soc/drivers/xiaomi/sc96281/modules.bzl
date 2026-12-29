def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/sc96281",
        out = "sc96281_charger.ko",
        config = "CONFIG_SC96281_CHARGER",
        srcs = [
            "drivers/xiaomi/sc96281/sc96281_charger.c",
        ],
    )
