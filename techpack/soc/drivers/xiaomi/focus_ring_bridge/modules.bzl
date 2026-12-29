def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/focus_ring_bridge",
        out = "focus_ring_bridge.ko",
        config = "CONFIG_MI_FOCUS_RING_BRIDGE",
        srcs = [
            "drivers/xiaomi/focus_ring_bridge/focus_ring_bridge.c",
        ],
    )
