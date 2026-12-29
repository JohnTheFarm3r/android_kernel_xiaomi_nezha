def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/qcom_adsp_pd_protocol",
        out = "qcom_adsp_pd_protocol.ko",
        config = "CONFIG_QCOM_ADSP_PD_PROTOCOL",
        srcs = [
            "drivers/xiaomi/qcom_adsp_pd_protocol/qcom_adsp_pd_protocol.c",
        ],
    )
