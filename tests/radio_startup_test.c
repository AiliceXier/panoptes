#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/radio_startup.h"
#include "sx128x_hal.h"

enum { READ_REGISTER = 0x19, SET_RX = 0x82 };
static unsigned transfers, fail_at, bad_reads, delays, resets, listens;
static uint8_t invalid_version;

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
    }
    return transfer_result();
}

static void delay_ms(unsigned ms)
{
    assert(ms == 50);
    delays++;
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
    puts("PASS: radio startup recovers from invalid versions and each failed setup transfer");
    return 0;
}
