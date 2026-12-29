def register_modules(registry):
    registry.register(
        name = "drivers/mihw/mist",
        out = "mist.ko",
        config = "CONFIG_MI_SOC",
        srcs = [
            # do not sort
            "drivers/mihw/include/mi_module.h",
            "drivers/mihw/mist/mist_dflt.h",
            "drivers/mihw/mist/mist_dflt.c",
            "drivers/mihw/mist/mist_gflt.h",
            "drivers/mihw/mist/mist_gflt.c",
            "drivers/mihw/mist/mist_lc.h",
            "drivers/mihw/mist/mist_lc.c",
            "kernel/sched/walt/walt.h",
            "include/linux/mi_soc.h",
            "include/linux/soc/qcom/msm_adreno_devfreq.h",
        ],
        deps = [
            # do not sort
            "drivers/soc/qcom/dcvs/qcom-dcvs",
            "drivers/clk/qcom/clk-qcom",
            "drivers/soc/qcom/dcvs/qcom-pmu-lib",
        ],
    )
