def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/bootinfo",
        out = "bootinfo.ko",
        config = "CONFIG_MI_BOOTINFO",
        srcs = [
            "drivers/xiaomi/bootinfo/bootinfo.c",
        ],
    )
