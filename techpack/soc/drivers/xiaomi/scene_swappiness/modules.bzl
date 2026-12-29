def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/scene_swappiness",
        out = "scene_swappiness.ko",
        config = "CONFIG_MI_SCENE_SWAPPINESS",
        srcs = [
            "drivers/xiaomi/scene_swappiness/scene_swappiness.c",
        ],
    )
