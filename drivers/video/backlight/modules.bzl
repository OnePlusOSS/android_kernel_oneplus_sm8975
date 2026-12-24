def register_modules(registry):
    registry.register(
        name = "drivers/video/backlight/qcom-spmi-wled",
        out = "qcom-spmi-wled.ko",
        config = "CONFIG_BACKLIGHT_QCOM_SPMI_WLED",
        srcs = [
            # do not sort
            "drivers/video/backlight/qcom-spmi-wled.c",
        ],
        deps = [
            # do not sort
#ifdef OPLUS_FEATURE_CHG_BASIC
            "//vendor/oplus/kernel/charger/bazel:oplus_chg_v2",
#else
#            "drivers/power/supply/qti_battery_charger",
#endif
        ],
    )
