def register_modules(registry):
    registry.register(
        name = "drivers/leds/flash/leds-qcom-flash",
        out = "leds-qcom-flash.ko",
        config = "CONFIG_LEDS_QCOM_FLASH",
        srcs = [
            # do not sort
            "drivers/leds/flash/leds-qcom-flash.c",
        ],
        deps = [
#ifdef OPLUS_FEATURE_CHG_BASIC
            "//vendor/oplus/kernel/charger/bazel:oplus_chg_v2",
#else
#            "drivers/power/supply/qti_battery_charger",
#endif
        ],
    )
