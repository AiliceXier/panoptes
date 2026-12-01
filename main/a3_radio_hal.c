#include "a3_radio_hal.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sx128x_hal.h"

#define E28_BUSY GPIO_NUM_1
#define E28_RESET GPIO_NUM_14
#define E28_SCK GPIO_NUM_39
#define E28_MOSI GPIO_NUM_40
#define E28_MISO GPIO_NUM_41
#define E28_NSS GPIO_NUM_42

enum { SPI_BUFFER_SIZE = 264 };
static const char *TAG = "a3_spi";

esp_err_t a3_radio_init(spi_device_handle_t *radio)
{
    const gpio_config_t busy = {
        .pin_bit_mask = 1ULL << E28_BUSY,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&busy));

    const gpio_config_t reset = {
        .pin_bit_mask = 1ULL << E28_RESET,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&reset));

    const spi_bus_config_t bus = {
        .sclk_io_num = E28_SCK,
        .mosi_io_num = E28_MOSI,
        .miso_io_num = E28_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_BUFFER_SIZE,
    };
    esp_err_t error = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    if (error != ESP_OK) {
        return error;
    }

    const spi_device_interface_config_t device = {
        .clock_speed_hz = 8 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = E28_NSS,
        .queue_size = 1,
    };
    return spi_bus_add_device(SPI3_HOST, &device, radio);
}

static sx128x_hal_status_t wait_for_radio(void)
{
    const int64_t deadline = esp_timer_get_time() + 150000;
    while (gpio_get_level(E28_BUSY)) {
        if (esp_timer_get_time() >= deadline) {
            ESP_LOGE(TAG, "BUSY stayed high. Check 3.3 V and U1 pins 9 and 10.");
            return SX128X_HAL_STATUS_ERROR;
        }
        esp_rom_delay_us(5);
    }
    return SX128X_HAL_STATUS_OK;
}

static sx128x_hal_status_t transfer(const void *context, const uint8_t *command,
                                   uint16_t command_length, const uint8_t *write_data,
                                   uint8_t *read_data, uint16_t data_length)
{
    const size_t length = (size_t)command_length + data_length;
    if (length > SPI_BUFFER_SIZE) {
        return SX128X_HAL_STATUS_ERROR;
    }

    static DMA_ATTR uint8_t tx[SPI_BUFFER_SIZE];
    static DMA_ATTR uint8_t rx[SPI_BUFFER_SIZE];
    memcpy(tx, command, command_length);
    if (write_data) {
        memcpy(tx + command_length, write_data, data_length);
    }
    spi_transaction_t transaction = {
        .length = length * 8,
        .tx_buffer = tx,
        .rx_buffer = read_data ? rx : NULL,
    };
    const spi_device_handle_t *radio = context;
    const esp_err_t error = spi_device_polling_transmit(*radio, &transaction);
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "SPI transfer failed: %s", esp_err_to_name(error));
        return SX128X_HAL_STATUS_ERROR;
    }
    if (read_data) {
        memcpy(read_data, rx + command_length, data_length);
    }
    return SX128X_HAL_STATUS_OK;
}

sx128x_hal_status_t sx128x_hal_write(const void *context, const uint8_t *command,
                                    uint16_t command_length, const uint8_t *data,
                                    uint16_t data_length)
{
    const sx128x_hal_status_t status = wait_for_radio();
    if (status != SX128X_HAL_STATUS_OK) {
        return status;
    }
    return transfer(context, command, command_length, data, NULL, data_length);
}

sx128x_hal_status_t sx128x_hal_read(const void *context, const uint8_t *command,
                                   uint16_t command_length, uint8_t *data,
                                   uint16_t data_length)
{
    const sx128x_hal_status_t status = wait_for_radio();
    if (status != SX128X_HAL_STATUS_OK) {
        return status;
    }
    return transfer(context, command, command_length, NULL, data, data_length);
}

sx128x_hal_status_t sx128x_hal_reset(const void *context)
{
    (void)context;
    gpio_set_level(E28_RESET, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(E28_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    return wait_for_radio();
}

sx128x_hal_status_t sx128x_hal_wakeup(const void *context)
{
    // GetStatus wakes the radio on the NSS falling edge. BUSY may already be high.
    const uint8_t get_status[] = {0xC0, SX128X_NOP};
    const sx128x_hal_status_t status = transfer(context, get_status, sizeof(get_status), NULL, NULL, 0);
    return status == SX128X_HAL_STATUS_OK ? wait_for_radio() : status;
}
