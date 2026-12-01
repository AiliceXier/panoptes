#include "radio_startup.h"
#include "wire.h"

sx128x_status_t radio_set_channel(const void *dev, unsigned mhz)
{
    sx128x_status_t status = sx128x_set_standby(dev, SX128X_STANDBY_CFG_RC);
    if (status != SX128X_STATUS_OK) return status;
    return sx128x_set_rf_freq(dev, mhz * UINT32_C(1000000));
}

// Each retry starts from a hardware reset. SPI3 and its device handle are registered once.
#define STARTUP_STEP(call) do { if ((call) != SX128X_STATUS_OK) return #call; } while (0)

const char *radio_start_chip(const void *dev, unsigned mhz, bool listen, uint8_t version[2],
                             void (*delay_ms)(unsigned))
{
    STARTUP_STEP(sx128x_reset(dev));
    for (int i = 0; i < 3; i++) {
        STARTUP_STEP(sx128x_read_register(dev, 0x0153, version, 2));
        if ((version[0] | version[1]) != 0 && (version[0] & version[1]) != 0xff) break;
        if (i == 2) return "version register";
        delay_ms(50);
    }
    STARTUP_STEP(sx128x_set_standby(dev, SX128X_STANDBY_CFG_RC));
    STARTUP_STEP(sx128x_set_pkt_type(dev, SX128X_PKT_TYPE_GFSK));
    STARTUP_STEP(radio_set_channel(dev, mhz));
    const sx128x_mod_params_gfsk_t mod = {.br_bw = SX128X_GFSK_BLE_BR_2_000_BW_2_4,
        .mod_ind = SX128X_GFSK_BLE_MOD_IND_0_50, .pulse_shape = SX128X_GFSK_FLRC_BLE_PULSE_SHAPE_BT_05};
    const sx128x_pkt_params_gfsk_t params = {.preamble_len = SX128X_GFSK_FLRC_PREAMBLE_LEN_32_BITS,
        .sync_word_len = SX128X_GFSK_SYNC_WORD_LEN_5_BYTE, .match_sync_word = SX128X_GFSK_FLRC_RX_MATCH_SYNCWORD_1,
        .header_type = SX128X_GFSK_FLRC_PKT_VAR_LEN, .pld_len_in_bytes = sizeof(video_packet_t),
        .crc_type = SX128X_GFSK_CRC_2_BYTES, .dc_free = SX128X_GFSK_FLRC_BLE_DC_FREE_ON};
    const uint8_t sync[5] = {0xd3, 0x59, 0xa6, 0x2c, 0x97};
    STARTUP_STEP(sx128x_set_gfsk_mod_params(dev, &mod));
    STARTUP_STEP(sx128x_set_gfsk_pkt_params(dev, &params));
    STARTUP_STEP(sx128x_set_gfsk_sync_word(dev, 1, sync, sizeof(sync)));
    STARTUP_STEP(sx128x_set_gfsk_flrc_sync_word_tolerance(dev, 0));
    STARTUP_STEP(sx128x_set_gfsk_crc_seed(dev, 0xffff));
    STARTUP_STEP(sx128x_set_gfsk_crc_polynomial(dev, 0x1021));
    STARTUP_STEP(sx128x_set_tx_params(dev, 0, SX128X_RAMP_20_US));
    STARTUP_STEP(sx128x_set_buffer_base_address(dev, 0, 0));
    const uint16_t irqs = SX128X_IRQ_RX_DONE | SX128X_IRQ_TX_DONE | SX128X_IRQ_TIMEOUT | SX128X_IRQ_CRC_ERROR;
    STARTUP_STEP(sx128x_set_dio_irq_params(dev, irqs, 0, 0, 0));
    STARTUP_STEP(sx128x_clear_irq_status(dev, SX128X_IRQ_ALL));
    if (listen) STARTUP_STEP(sx128x_set_rx(dev, SX128X_TICK_SIZE_1000_US, UINT16_MAX));
    return NULL;
}
