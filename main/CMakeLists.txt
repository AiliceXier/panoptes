idf_component_register(SRCS "app.c" "radio.c" "radio_startup.c" "a3_radio_hal.c" "semtech/sx128x.c"
    "camera_tx.c" "receiver.c" "display.c" "wire.c" "battery.c"
    PRIV_INCLUDE_DIRS "." "semtech"
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_i2c esp_driver_uart esp_timer esp_lcd esp_hw_support esp_app_format)
