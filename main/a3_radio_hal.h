#pragma once

#include "driver/spi_master.h"
#include "esp_err.h"

esp_err_t a3_radio_init(spi_device_handle_t *radio);
