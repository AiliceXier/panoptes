#include "video.h"
#include "fhss.h"
#include "a3_radio_hal.h"
#include "sx128x.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"

static spi_device_handle_t dev;
#define RADIO(call) ESP_ERROR_CHECK((call) == SX128X_STATUS_OK ? ESP_OK : ESP_FAIL)

unsigned radio_channel(uint32_t id)
{
#ifdef CONFIG_A3_FHSS
    return fhss_mhz(id);
#else
    (void)id;
    return CONFIG_A3_FIXED_MHZ;
#endif
}

void radio_tune(unsigned mhz)
{
    RADIO(sx128x_set_standby(&dev, SX128X_STANDBY_CFG_RC));
    RADIO(sx128x_set_rf_freq(&dev, mhz * UINT32_C(1000000)));
}

void radio_init(void)
{
    ESP_ERROR_CHECK(a3_radio_init(&dev));
    RADIO(sx128x_reset(&dev));
    uint8_t version[2] = {0};
    for (int i = 0; i < 3; i++) {
        RADIO(sx128x_read_register(&dev, 0x0153, version, 2));
        if ((version[0] | version[1]) != 0 && (version[0] & version[1]) != 0xff) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    ESP_LOGI("radio", "E28 version %02X%02X, video GFSK 2 Mbit/s", version[0], version[1]);
    ESP_ERROR_CHECK((version[0] | version[1]) && (version[0] & version[1]) != 0xff ? ESP_OK : ESP_FAIL);
    RADIO(sx128x_set_standby(&dev, SX128X_STANDBY_CFG_RC));
    RADIO(sx128x_set_pkt_type(&dev, SX128X_PKT_TYPE_GFSK));
    radio_tune(radio_channel(0));
    const sx128x_mod_params_gfsk_t mod = {.br_bw = SX128X_GFSK_BLE_BR_2_000_BW_2_4,
        .mod_ind = SX128X_GFSK_BLE_MOD_IND_0_50, .pulse_shape = SX128X_GFSK_FLRC_BLE_PULSE_SHAPE_BT_05};
    const sx128x_pkt_params_gfsk_t params = {.preamble_len = SX128X_GFSK_FLRC_PREAMBLE_LEN_32_BITS,
        .sync_word_len = SX128X_GFSK_SYNC_WORD_LEN_5_BYTE, .match_sync_word = SX128X_GFSK_FLRC_RX_MATCH_SYNCWORD_1,
        .header_type = SX128X_GFSK_FLRC_PKT_VAR_LEN, .pld_len_in_bytes = sizeof(video_packet_t),
        .crc_type = SX128X_GFSK_CRC_2_BYTES, .dc_free = SX128X_GFSK_FLRC_BLE_DC_FREE_ON};
    const uint8_t sync[5] = {0xd3, 0x59, 0xa6, 0x2c, 0x97};
    RADIO(sx128x_set_gfsk_mod_params(&dev, &mod));
    RADIO(sx128x_set_gfsk_pkt_params(&dev, &params));
    RADIO(sx128x_set_gfsk_sync_word(&dev, 1, sync, sizeof(sync)));
    RADIO(sx128x_set_gfsk_flrc_sync_word_tolerance(&dev, 0));
    RADIO(sx128x_set_gfsk_crc_seed(&dev, 0xffff));
    RADIO(sx128x_set_gfsk_crc_polynomial(&dev, 0x1021));
    RADIO(sx128x_set_tx_params(&dev, 0, SX128X_RAMP_20_US));
    RADIO(sx128x_set_buffer_base_address(&dev, 0, 0));
    const uint16_t irqs = SX128X_IRQ_RX_DONE | SX128X_IRQ_TX_DONE | SX128X_IRQ_TIMEOUT | SX128X_IRQ_CRC_ERROR;
    RADIO(sx128x_set_dio_irq_params(&dev, irqs, 0, 0, 0));
    RADIO(sx128x_clear_irq_status(&dev, SX128X_IRQ_ALL));
}

void radio_listen(void)
{
    RADIO(sx128x_clear_irq_status(&dev, SX128X_IRQ_ALL));
    RADIO(sx128x_set_rx(&dev, SX128X_TICK_SIZE_1000_US, UINT16_MAX));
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
        RADIO(sx128x_get_irq_status(&dev, &irq));
        if (irq & SX128X_IRQ_TX_DONE) return true;
    } while (!(irq & SX128X_IRQ_TIMEOUT) && esp_timer_get_time() < end);
    RADIO(sx128x_set_standby(&dev, SX128X_STANDBY_CFG_RC));
    return false;
}

bool radio_read(video_packet_t *p, int *rssi)
{
    sx128x_irq_mask_t irq;
    RADIO(sx128x_get_irq_status(&dev, &irq));
    if (!irq) return false;
    RADIO(sx128x_clear_irq_status(&dev, irq));
    if (!(irq & SX128X_IRQ_RX_DONE) || (irq & SX128X_IRQ_CRC_ERROR)) return false;
    sx128x_rx_buffer_status_t buf;
    RADIO(sx128x_get_rx_buffer_status(&dev, &buf));
    if (buf.pld_len_in_bytes != sizeof(*p)) return false;
    RADIO(sx128x_read_buffer(&dev, buf.buffer_start_pointer, (uint8_t *)p, sizeof(*p)));
    if (!valid_packet(p)) return false;
    sx128x_pkt_status_gfsk_t status;
    RADIO(sx128x_get_gfsk_pkt_status(&dev, &status));
    *rssi = status.rssi;
    return true;
}
