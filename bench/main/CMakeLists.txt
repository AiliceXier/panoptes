idf_component_register(
    SRCS "bench_app.c" "bench_link.c" "bench_radio.c"
        "../../main/radio_startup.c" "../../main/semtech/sx128x.c"
        "../../prototype/a4_wire.c" "../../prototype/a4_fec.c"
    PRIV_INCLUDE_DIRS "." "../../main" "../../main/semtech" "../../prototype"
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_uart esp_timer esp_hw_support esp_app_format)
