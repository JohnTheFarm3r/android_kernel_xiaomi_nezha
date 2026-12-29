def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/jtag-io",
        out = "jtag-io.ko",
        config = "CONFIG_MI_T2_JTAG",
        srcs = [
            "drivers/xiaomi/jtag-io/jtag-io.c",
        ],
    )
