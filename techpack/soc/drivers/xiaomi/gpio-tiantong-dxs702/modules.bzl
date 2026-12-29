def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/gpio-tiantong-dxs702",
        out = "gpio-tiantong-dxs702.ko",
        config = "CONFIG_GPIO_TIANTONG_DXS702",
        srcs = [
            "drivers/xiaomi/gpio-tiantong-dxs702/gpio-tiantong-dxs702.c",
        ],
    )
