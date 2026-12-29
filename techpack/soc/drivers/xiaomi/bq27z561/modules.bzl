def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/bq27z561",
        out = "bq27z561.ko",
        config = "CONFIG_BQ27Z561_FG",
        srcs = [
            "drivers/xiaomi/bq27z561/bq27z561.c",
        ],
    )
