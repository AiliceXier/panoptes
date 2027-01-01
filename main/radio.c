#include "video.h"
#include "fhss.h"
#include "a3_radio_hal.h"
#include "radio_startup.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static spi_device_handle_t dev;
#define RADIO(call) do { \
    if ((call) != SX128X_STATUS_OK) { \
        ESP_LOGW("radio", "E28 runtime failure at %s", #call); \
        return false; \
    } \
} while (0)

unsigned radio_channel(uint32_t id)
{
#ifdef CONFIG_A3_FHSS
    return fhss_mhz(id);
#else
    (void)id;
    return CONFIG_A3_FIXED_MHZ;
#endif
}

bool radio_tune(unsigned mhz)
{
    RADIO(radio_set_channel(&dev, mhz));
    return true;
}

void radio_bus_init(void)
{
    ESP_ERROR_CHECK(a3_radio_init(&dev));
}

static void delay_ms(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

void radio_init(bool listen)
{
    for (;;) {
        uint8_t version[2] = {0};
        const char *failed = radio_start_chip(&dev, radio_channel(0), listen, version, delay_ms);
        if (!failed) {
            ESP_LOGI("radio", "E28 version %02X%02X, video GFSK 2 Mbit/s", version[0], version[1]);
            return;
        }
        ESP_LOGW("radio", "E28 startup failed at %s (version %02X%02X), retry in 1 s",
                 failed, version[0], version[1]);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void radio_recover(bool listen)
{
    // Limit retries even if setup succeeds but the first runtime command fails.
    delay_ms(250);
    radio_init(listen);
}

bool radio_listen(void)
{
    RADIO(sx128x_clear_irq_status(&dev, SX128X_IRQ_ALL));
    RADIO(sx128x_set_rx(&dev, SX128X_TICK_SIZE_1000_US, UINT16_MAX));
    return true;
}

bool radio_listening(void)
{
    RADIO(radio_check_rx(&dev));
    return true;
}

bool radio_send(const video_packet_t *p)
{
    RADIO(sx128x_clear_irq_status(&dev, SX128X_IRQ_ALL));
    RADIO(sx128x_write_buffer(&dev, 0, (const uint8_t *)p, sizeof(*p)));
    RADIO(sx128x_set_tx(&dev, SX128X_TICK_SIZE_1000_US, 15));
    int64_t end = esp_timer_get_time() + 20000;
    sx128x_irq_mask_t irq = 0;
    do {
        esp_rom_delay_us(60);
        RADIO(radio_get_irq(&dev, &irq));
        if (irq & SX128X_IRQ_TX_DONE) return true;
    } while (!(irq & SX128X_IRQ_TIMEOUT) && esp_timer_get_time() < end);
    ESP_LOGW("radio", "E28 TX timeout");
    RADIO(sx128x_set_standby(&dev, SX128X_STANDBY_CFG_RC));
    return false;
}

bool radio_read(video_packet_t *p, bool *received)
{
    RADIO(radio_fetch_packet(&dev, p, received));
    *received = *received && valid_packet(p);
    return true;
}

bool radio_packet_rssi(int *rssi)
{
    sx128x_pkt_status_gfsk_t status;
    RADIO(sx128x_get_gfsk_pkt_status(&dev, &status));
    *rssi = status.rssi;
    return true;
}
