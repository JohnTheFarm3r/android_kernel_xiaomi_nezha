def register_modules(registry):
    registry.register(
        name = "drivers/xiaomi/mitee/mitee_dlkm",
        out = "mitee_dlkm.ko",
        config = "CONFIG_MITEE",
        srcs = [
            # do not sort
            "drivers/xiaomi/mitee/main.c",
            "drivers/xiaomi/mitee/call.c",
            "drivers/xiaomi/mitee/rpc.c",
            "drivers/xiaomi/mitee/supp.c",
            "drivers/xiaomi/mitee/msgq.c",
            "drivers/xiaomi/mitee/mem.c",
            "drivers/xiaomi/mitee/log.c",
            "drivers/xiaomi/mitee/tui.c",
            "drivers/xiaomi/mitee/tee_core.c",
            "drivers/xiaomi/mitee/tee_shm.c",
            "drivers/xiaomi/mitee/tee_shm_pool.c",
            "drivers/xiaomi/mitee/mitee.h",
            "drivers/xiaomi/mitee/optee_msg.h",
            "drivers/xiaomi/mitee/optee_rpc_cmd.h",
            "drivers/xiaomi/mitee/tee_private.h",
        ],
        deps = [
            # do not sort
            "drivers/soc/qcom/minidump",
            "drivers/soc/qcom/secure_buffer",
            "drivers/firmware/qcom/qcom-scm",
            "drivers/virt/gunyah/gh_rm_drv",
            "drivers/virt/gunyah/gh_msgq",
        ],
    )
