def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/gpio-mi-t1",
        out = "gpio-mi-t1.ko",
        config = "CONFIG_MI_T1_GPIO",
        srcs = [
            "drivers/xiaomi/gpio-mi-t1/gpio-mi-t1.c",
        ],
        deps = [
            "drivers/remoteproc/rproc_qcom_common",
        ],
    )
