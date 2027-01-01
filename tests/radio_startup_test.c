#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/radio_startup.h"
#include "sx128x_hal.h"

enum {
    GET_IRQ_STATUS = 0x15, GET_RX_BUFFER_STATUS = 0x17, READ_REGISTER = 0x19,
    READ_BUFFER = 0x1b, SET_RX = 0x82, GET_STATUS = 0xc0
};
static unsigned transfers, fail_at, bad_reads, delays, resets, listens;
static uint8_t invalid_version;
static sx128x_irq_mask_t irq;
static uint8_t chip_status, packet_size;
static const video_packet_t packet = {.frame_id = 42, .jpeg_len = 1024, .magic = VIDEO_MAGIC,
                                      .version = VIDEO_VERSION, .data = {0xab}};

static sx128x_hal_status_t transfer_result(void)
{
    return ++transfers == fail_at ? SX128X_HAL_STATUS_ERROR : SX128X_HAL_STATUS_OK;
}

sx128x_hal_status_t sx128x_hal_reset(const void *dev)
{
    (void)dev;
    transfers = 0;
    resets++;
    return transfer_result();
}

sx128x_hal_status_t sx128x_hal_wakeup(const void *dev)
{
    (void)dev;
    return transfer_result();
}

sx128x_hal_status_t sx128x_hal_write(const void *dev, const uint8_t *cmd, uint16_t cmd_len,
                                    const uint8_t *data, uint16_t len)
{
    (void)dev; (void)data; (void)len;
    assert(cmd_len);
    sx128x_hal_status_t status = transfer_result();
    if (status == SX128X_HAL_STATUS_OK && cmd[0] == SET_RX) {
        assert(cmd_len == 4 && cmd[2] == 0xff && cmd[3] == 0xff);
        listens++;
    }
    return status;
}

sx128x_hal_status_t sx128x_hal_read(const void *dev, const uint8_t *cmd, uint16_t cmd_len,
                                   uint8_t *data, uint16_t len)
{
    (void)dev;
    memset(data, 0, len);
    if (cmd_len >= 3 && cmd[0] == READ_REGISTER && cmd[1] == 0x01 && cmd[2] == 0x53) {
        assert(len == 2);
        if (bad_reads) {
            bad_reads--;
            memset(data, invalid_version, len);
        } else {
            data[0] = 0xa9;
            data[1] = 0xb5;
        }
    } else if (cmd[0] == GET_IRQ_STATUS) {
        assert(len == 2);
        data[0] = irq >> 8;
        data[1] = (uint8_t)irq;
    } else if (cmd[0] == GET_STATUS) {
        assert(len == 1);
        data[0] = chip_status;
    } else if (cmd[0] == GET_RX_BUFFER_STATUS) {
        assert(len == 2);
        data[0] = packet_size;
        data[1] = 3;
    } else if (cmd[0] == READ_BUFFER) {
        assert(len == sizeof(packet) && cmd[1] == 3);
        memcpy(data, &packet, len);
    }
    return transfer_result();
}

static void delay_ms(unsigned ms)
{
    assert(ms == 50);
    delays++;
}

static void test_runtime(void)
{
    uint8_t version[2];
    video_packet_t p;
    bool received = true;
    irq = 0;
    assert(radio_fetch_packet(NULL, &p, &received) == SX128X_STATUS_OK && !received);
    chip_status = SX128X_CHIP_MODE_RX << 5;
    assert(radio_check_rx(NULL) == SX128X_STATUS_OK);
    fail_at = transfers + 1;
    assert(radio_check_rx(NULL) != SX128X_STATUS_OK);
    fail_at = 0;
    chip_status = 0;
    assert(radio_check_rx(NULL) != SX128X_STATUS_OK);
    chip_status = SX128X_CHIP_MODE_STBY_RC << 5;
    assert(radio_check_rx(NULL) != SX128X_STATUS_OK);
    irq = UINT16_MAX;
    sx128x_irq_mask_t tx_irq;
    assert(radio_get_irq(NULL, &tx_irq) != SX128X_STATUS_OK);
    assert(radio_fetch_packet(NULL, &p, &received) != SX128X_STATUS_OK && !received);
    packet_size = sizeof(packet);
    irq = SX128X_IRQ_CRC_ERROR | SX128X_IRQ_RX_DONE;
    unsigned start = transfers;
    assert(radio_fetch_packet(NULL, &p, &received) == SX128X_STATUS_OK && !received);
    assert(transfers == start + 2); // Read and clear IRQ only.
    irq = SX128X_IRQ_RX_DONE;
    packet_size--;
    assert(radio_fetch_packet(NULL, &p, &received) == SX128X_STATUS_OK && !received);
    packet_size++;
    // Each RX transfer can fail independently. Never publish partial data.
    for (unsigned i = 1; i <= 4; i++) {
        received = true;
        fail_at = transfers + i;
        assert(radio_fetch_packet(NULL, &p, &received) != SX128X_STATUS_OK && !received);
        assert(transfers == fail_at);
        fail_at = 0;
        assert(radio_start_chip(NULL, 2405, true, version, delay_ms) == NULL);
        assert(radio_fetch_packet(NULL, &p, &received) == SX128X_STATUS_OK && received);
        assert(memcmp(&p, &packet, sizeof(packet)) == 0);
    }
}

int main(void)
{
    uint8_t version[2];
    for (int receiver = 0; receiver <= 1; receiver++) {
        listens = 0;
        assert(radio_start_chip(NULL, 2475, receiver, version, delay_ms) == NULL);
        assert(listens == (unsigned)receiver && version[0] == 0xa9 && version[1] == 0xb5);
        unsigned healthy_length = transfers;
        // A fault in any SPI command, including the initial SetRx, ends this attempt.
        for (unsigned i = 1; i <= healthy_length; i++) {
            fail_at = i;
            assert(radio_start_chip(NULL, 2475, receiver, version, delay_ms) != NULL);
            assert(transfers == i);
            fail_at = 0;
            unsigned previous_resets = resets;
            assert(radio_start_chip(NULL, 2475, receiver, version, delay_ms) == NULL);
            assert(resets == previous_resets + 1 && transfers == healthy_length);
        }
    }
    for (int all_ones = 0; all_ones <= 1; all_ones++) {
        invalid_version = all_ones ? 0xff : 0;
        bad_reads = 5;
        delays = listens = 0;
        assert(radio_start_chip(NULL, 2405, true, version, delay_ms) != NULL);
        assert(bad_reads == 2 && delays == 2 && listens == 0);
        assert(radio_start_chip(NULL, 2405, true, version, delay_ms) == NULL);
        assert(delays == 4 && listens == 1);
    }
    test_runtime();
    puts("PASS: startup and runtime radio faults, quiet RX and CRC rejection");
    return 0;
}
