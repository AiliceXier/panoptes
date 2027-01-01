#include "bench_radio.h"

#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "radio_startup.h"
#include "sx128x_hal.h"

enum { DMA_BYTES = 264, START_BUSY_US = 150000, RUN_BUSY_US = 600, TX_GUARD_US = 20000 };

typedef struct {
    gpio_num_t nss, busy, dio1, reset;
    spi_device_handle_t spi;
    bool starting, listening;
    int64_t tx_deadline;
} radio_t;

static radio_t radios[2] = {
    {.nss = GPIO_NUM_42, .busy = GPIO_NUM_1,  .dio1 = GPIO_NUM_2,  .reset = GPIO_NUM_14},
    {.nss = GPIO_NUM_38, .busy = GPIO_NUM_21, .dio1 = GPIO_NUM_47, .reset = GPIO_NUM_13},
};
static unsigned enabled;
static const char *TAG = "bench_radio";

static void delay_ms(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) + 1);
}

static sx128x_hal_status_t ready(const radio_t *r)
{
    if (!gpio_get_level(r->busy)) return SX128X_HAL_STATUS_OK;
    int64_t limit = esp_timer_get_time() + (r->starting ? START_BUSY_US : RUN_BUSY_US);
    while (gpio_get_level(r->busy)) {
        if (esp_timer_get_time() >= limit) return SX128X_HAL_STATUS_ERROR;
        esp_rom_delay_us(2);
    }
    return SX128X_HAL_STATUS_OK;
}

// SPI is serialized, but the two chips can transmit concurrently. No DMA pointer
// escapes this synchronous transfer, even if the input packet resides in PSRAM.
static sx128x_hal_status_t transfer(const radio_t *r, const uint8_t *cmd, uint16_t cmd_len,
                                   const uint8_t *src, uint8_t *dst, uint16_t len)
{
    static DMA_ATTR uint8_t tx[DMA_BYTES], rx[DMA_BYTES];
    size_t total = (size_t)cmd_len + len;
    if (!cmd || !cmd_len || total > DMA_BYTES) return SX128X_HAL_STATUS_ERROR;
    memcpy(tx, cmd, cmd_len);
    if (src) memcpy(tx + cmd_len, src, len);
    else memset(tx + cmd_len, SX128X_NOP, len);
    spi_transaction_t op = {
        .length = total * 8,
        .tx_buffer = tx,
        .rx_buffer = dst ? rx : NULL,
    };
    if (spi_device_polling_transmit(r->spi, &op) != ESP_OK) return SX128X_HAL_STATUS_ERROR;
    if (dst) memcpy(dst, rx + cmd_len, len);
    return SX128X_HAL_STATUS_OK;
}

sx128x_hal_status_t sx128x_hal_write(const void *ctx, const uint8_t *cmd, uint16_t cmd_len,
                                    const uint8_t *data, uint16_t len)
{
    if ((len && !data) || ready(ctx) != SX128X_HAL_STATUS_OK) return SX128X_HAL_STATUS_ERROR;
    return transfer(ctx, cmd, cmd_len, data, NULL, len);
}

sx128x_hal_status_t sx128x_hal_read(const void *ctx, const uint8_t *cmd, uint16_t cmd_len,
                                   uint8_t *data, uint16_t len)
{
    if ((len && !data) || ready(ctx) != SX128X_HAL_STATUS_OK) return SX128X_HAL_STATUS_ERROR;
    return transfer(ctx, cmd, cmd_len, NULL, data, len);
}

sx128x_hal_status_t sx128x_hal_reset(const void *ctx)
{
    const radio_t *r = ctx;
    if (gpio_set_level(r->reset, 0) != ESP_OK) return SX128X_HAL_STATUS_ERROR;
    delay_ms(20);
    if (gpio_set_level(r->reset, 1) != ESP_OK) return SX128X_HAL_STATUS_ERROR;
    delay_ms(50);
    return ready(r);
}

sx128x_hal_status_t sx128x_hal_wakeup(const void *ctx)
{
    const uint8_t status[] = {0xc0, SX128X_NOP};
    if (transfer(ctx, status, sizeof(status), NULL, NULL, 0) != SX128X_HAL_STATUS_OK)
        return SX128X_HAL_STATUS_ERROR;
    return ready(ctx);
}

static bool bus_init(void)
{
    if (radios[0].spi) return true;
    gpio_config_t outputs = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << radios[0].reset) | (1ULL << radios[1].reset),
    };
    if (gpio_config(&outputs) != ESP_OK) return false;
    for (unsigned i = 0; i < 2; ++i)
        if (gpio_set_level(radios[i].reset, 0) != ESP_OK) return false;
    gpio_config_t inputs = {.mode = GPIO_MODE_INPUT, .pull_down_en = GPIO_PULLDOWN_ENABLE};
    for (unsigned i = 0; i < 2; ++i)
        inputs.pin_bit_mask |= (1ULL << radios[i].busy) | (1ULL << radios[i].dio1);
    if (gpio_config(&inputs) != ESP_OK) return false;

    const spi_bus_config_t bus = {
        .sclk_io_num = GPIO_NUM_39, .mosi_io_num = GPIO_NUM_40, .miso_io_num = GPIO_NUM_41,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = DMA_BYTES,
    };
    if (spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
    for (unsigned i = 0; i < 2; ++i) {
        spi_device_interface_config_t device = {
            .clock_speed_hz = 8000000, .mode = 0, .spics_io_num = radios[i].nss, .queue_size = 1,
        };
        if (spi_bus_add_device(SPI3_HOST, &device, &radios[i].spi) != ESP_OK) {
            if (i) spi_bus_remove_device(radios[0].spi);
            radios[0].spi = radios[1].spi = NULL;
            spi_bus_free(SPI3_HOST);
            return false;
        }
    }
    return true;
}

static bool frequency_ok(unsigned mhz)
{
    return mhz >= 2405 && mhz <= 2480;
}

static bool set_direction(radio_t *r, bool listen)
{
    r->tx_deadline = 0;
    r->listening = listen;
    if (sx128x_clear_irq_status(r, SX128X_IRQ_ALL) != SX128X_STATUS_OK) return false;
    return !listen || sx128x_set_rx(r, SX128X_TICK_SIZE_1000_US, UINT16_MAX) == SX128X_STATUS_OK;
}

bool bench_radio_init(unsigned mask, bool listen, unsigned a_mhz, unsigned b_mhz)
{
    if (enabled || !mask || mask > 3 || ((mask & 1) && !frequency_ok(a_mhz)) ||
        ((mask & 2) && !frequency_ok(b_mhz)) || !bus_init()) return false;
    // Hold both resets low before any SPI commands. Finish the first chip's
    // reset and first SPI access before taking the other chip out of reset.
    for (unsigned i = 0; i < 2; ++i)
        if (gpio_set_level(radios[i].reset, 0) != ESP_OK) return false;
    const uint16_t irqs = SX128X_IRQ_TX_DONE | SX128X_IRQ_TIMEOUT | SX128X_IRQ_RX_DONE | SX128X_IRQ_CRC_ERROR;
    for (unsigned i = 0; i < 2; ++i) {
        if (!(mask & (1u << i))) continue;
        radio_t *r = &radios[i];
        unsigned mhz = i ? b_mhz : a_mhz;
        uint8_t version[2] = {0};
        r->starting = true;
        const char *failed = radio_start_chip(r, mhz, false, version, delay_ms);
        if (!failed && sx128x_set_dio_irq_params(r, irqs, irqs, 0, 0) != SX128X_STATUS_OK)
            failed = "DIO1 mapping";
        if (!failed && !set_direction(r, listen)) failed = "initial direction";
        r->starting = false;
        if (failed) {
            ESP_LOGE(TAG, "E28 %c failed at %s", 'A' + i, failed);
            gpio_set_level(radios[0].reset, 0);
            gpio_set_level(radios[1].reset, 0);
            return false;
        }
        ESP_LOGI(TAG, "E28 %c version=%02X%02X MHz=%u", 'A' + i, version[0], version[1], mhz);
    }
    enabled = mask;
    return true;
}

static bool active(unsigned lane)
{
    return lane < 2 && (enabled & (1u << lane));
}

bool bench_radio_tune(unsigned lane, unsigned mhz, bool listen)
{
    if (!active(lane) || !frequency_ok(mhz)) return false;
    radio_t *r = &radios[lane];
    return radio_set_channel(r, mhz) == SX128X_STATUS_OK && set_direction(r, listen);
}

bool bench_radio_launch(unsigned lane, const uint8_t *data)
{
    if (!active(lane) || !data) return false;
    radio_t *r = &radios[lane];
    if (r->listening || r->tx_deadline ||
        sx128x_clear_irq_status(r, SX128X_IRQ_ALL) != SX128X_STATUS_OK ||
        sx128x_write_buffer(r, 0, data, sizeof(video_packet_t)) != SX128X_STATUS_OK ||
        sx128x_set_tx(r, SX128X_TICK_SIZE_1000_US, 15) != SX128X_STATUS_OK) return false;
    r->tx_deadline = esp_timer_get_time() + TX_GUARD_US;
    return true;
}

bool bench_radio_poll(unsigned lane, bool *done)
{
    if (!done) return false;
    *done = false;
    if (!active(lane)) return false;
    radio_t *r = &radios[lane];
    if (!r->tx_deadline || esp_timer_get_time() >= r->tx_deadline) return false;
    if (!gpio_get_level(r->dio1)) return true;
    sx128x_irq_mask_t irq;
    if (radio_get_irq(r, &irq) != SX128X_STATUS_OK || (irq & SX128X_IRQ_TIMEOUT)) return false;
    if (irq & SX128X_IRQ_TX_DONE) {
        // The next launch clears this IRQ before sending a new packet.
        r->tx_deadline = 0;
        *done = true;
    }
    return true;
}

bool bench_radio_fetch(unsigned lane, uint8_t *data, bool *received)
{
    if (!received) return false;
    *received = false;
    if (!active(lane) || !data) return false;
    radio_t *r = &radios[lane];
    if (!r->listening) return false;
    if (!gpio_get_level(r->dio1)) return true;
    // The common reader only checks hardware CRC and exact payload length.
    // Avoid imposing A3 alignment, aliasing or version checks on v2 packets.
    video_packet_t packet;
    if (radio_fetch_packet(r, &packet, received) != SX128X_STATUS_OK) return false;
    if (*received) memcpy(data, &packet, sizeof(packet));
    return true;
}

void bench_radio_stop(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        if (!active(i)) continue;
        radio_t *r = &radios[i];
        if (sx128x_set_standby(r, SX128X_STANDBY_CFG_RC) != SX128X_STATUS_OK)
            gpio_set_level(r->reset, 0);
        r->tx_deadline = 0;
    }
    enabled = 0;
}
