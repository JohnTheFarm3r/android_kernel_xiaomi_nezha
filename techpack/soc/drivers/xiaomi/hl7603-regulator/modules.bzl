def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/hl7603-regulator",
        out = "hl7603-regulator.ko",
        config = "CONFIG_HL7603_REGULATOR",
        srcs = [
            "drivers/xiaomi/hl7603-regulator/hl7603-regulator.c",
        ],
    )
