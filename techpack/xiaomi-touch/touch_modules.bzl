load("//build/kernel/kleaf:kernel.bzl", "ddk_module", "kernel_module_group")

_COMMON_DEFINES = [
    "TOUCH_FOD_SUPPORT",
    "TOUCH_MULTI_PANEL_NOTIFIER_SUPPORT",
    "TOUCH_THP_SUPPORT",
]

def define_touch_modules(target, variant):
    kernel_build = "{}_{}".format(target, variant)
    soc = "//soc-repo:{}/".format(kernel_build)

    ddk_module(
        name = "{}_xiaomi_touch".format(kernel_build),
        out = "xiaomi_touch.ko",
        srcs = native.glob(["xiaomi/*.c"]),
        kernel_build = "//soc-repo:{}_base_kernel".format(kernel_build),
        local_defines = _COMMON_DEFINES + ["CONFIG_TOUCHSCREEN_XIAOMITOUCH"],
        deps = [
            ":xiaomi_touch_headers",
            "//soc-repo:all_headers",
            soc + "drivers/misc/miev",
            soc + "drivers/soc/qcom/panel_event_notifier",
        ],
    )

    ddk_module(
        name = "{}_synaptics_tcm2".format(kernel_build),
        out = "synaptics_tcm2.ko",
        srcs = native.glob(
            [
                "p2/*.c",
                "p2/qts/*.c",
                "p2/tcm/*.c",
            ],
            exclude = ["p2/syna_tcm2_platform_i2c.c"],
        ),
        kernel_build = "//soc-repo:{}_base_kernel".format(kernel_build),
        local_defines = _COMMON_DEFINES + [
            "CONFIG_TOUCHSCREEN_SYNA_TCM2",
            "CONFIG_TOUCHSCREEN_SYNA_TCM2_REFLASH",
            "CONFIG_TOUCHSCREEN_SYNA_TCM2_SYSFS",
            "CONFIG_TOUCHSCREEN_SYNA_TCM2_TESTING",
            "CONFIG_TRUSTED_TOUCH",
            "TOUCH_SPI_CS_CLK_DELAY",
            "TOUCH_SYNA_BOOTLOADER_RECOVERY",
            "TOUCH_THERMAL_TEMPERATURE",
        ],
        deps = [
            ":synaptics_tcm2_headers",
            ":xiaomi_touch_headers",
            ":{}_xiaomi_touch".format(kernel_build),
            "//soc-repo:all_headers",
            soc + "drivers/misc/miev",
            soc + "drivers/pinctrl/qcom/pinctrl-msm",
            soc + "drivers/soc/qcom/panel_event_notifier",
            soc + "drivers/virt/gunyah/gh_irq_lend",
            soc + "drivers/virt/gunyah/gh_mem_notifier",
            soc + "drivers/virt/gunyah/gh_rm_drv",
        ],
    )

    kernel_module_group(
        name = "{}_touch_modules".format(kernel_build),
        srcs = [
            ":{}_synaptics_tcm2".format(kernel_build),
            ":{}_xiaomi_touch".format(kernel_build),
        ],
    )
