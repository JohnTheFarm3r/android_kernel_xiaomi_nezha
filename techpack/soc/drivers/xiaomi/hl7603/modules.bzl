def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/hl7603",
        out = "hl7603.ko",
        config = "CONFIG_HL7603_BOOST_BYPASS",
        srcs = [
            "drivers/xiaomi/hl7603/hl7603.c",
        ],
    )
