def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mi_proc_exit",
        out = "mi_proc_exit.ko",
        config = "CONFIG_MI_PROC_EXIT",
        srcs = [
            "drivers/xiaomi/mi_proc_exit/mi_proc_exit.c",
        ],
    )
