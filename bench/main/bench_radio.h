#pragma once
#include <stdbool.h>
#include <stdint.h>

// One owner for both radios and their shared SPI bus. mask bit 0 = A, bit 1 = B.
// Only for the separate two-E28 S3 fixture. GPIO14 and GPIO13 are dedicated resets.
bool bench_radio_init(unsigned mask, bool listen, unsigned a_mhz, unsigned b_mhz);
// Explicitly cancels any unfinished packet on this lane and clears stale IRQs.
bool bench_radio_tune(unsigned lane, unsigned mhz, bool listen);

// Buffers hold exactly 248 bytes. Launch returns after SetTx, before TX_DONE.
// Poll only outstanding lanes. The caller must enforce its own slot deadline.
// A successful call with a false output flag means no completion / usable packet.
bool bench_radio_launch(unsigned lane, const uint8_t *data);
bool bench_radio_poll(unsigned lane, bool *done);
bool bench_radio_fetch(unsigned lane, uint8_t *data, bool *received);

// Standby both enabled radios. The bus can be reused by a later init.
void bench_radio_stop(void);
