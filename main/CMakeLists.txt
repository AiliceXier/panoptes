idf_component_register(SRCS "app.c" "radio.c" "radio_startup.c" "a3_radio_hal.c" "semtech/sx128x.c"
    "camera_tx.c" "camera_vga_probe.c" "receiver.c" "display.c" "wire.c" "battery.c"
    PRIV_INCLUDE_DIRS "." "semtech"
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_i2c esp_driver_uart esp_timer esp_lcd esp_hw_support esp_app_format)

# Keep v2 completely out of both A3 live images and the single-Q probe.
if(CONFIG_A3_PROBE_SWEEP)
    target_sources(${COMPONENT_LIB} PRIVATE "probe_loopback.c" "../prototype/a4_fec.c" "../prototype/a4_wire.c")
    target_include_directories(${COMPONENT_LIB} PRIVATE "../prototype")
endif()
