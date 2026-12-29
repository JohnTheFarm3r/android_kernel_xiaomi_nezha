def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/stm_st54se_gpio",
        out = "stm_st54se_gpio.ko",
        config = "CONFIG_MI_ST54SE_GPIO",
        srcs = [
            "drivers/xiaomi/stm_st54se_gpio/stm_st54se_gpio.c",
        ],
    )
