def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/sc8581",
        out = "sc8581.ko",
        config = "CONFIG_SC8581_CHARGER_PUMP",
        srcs = [
            "drivers/xiaomi/sc8581/sc8581.c",
        ],
    )
