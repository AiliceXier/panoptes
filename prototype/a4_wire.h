#pragma once
#include "a4_fec.h"
#include <stddef.h>

enum {
    A4_PACKET = 248, A4_HEADER = 24, A4_MAX_BYTES = 65535,
    A4_GROUP_BYTES = A4_FEC_BYTES * A4_FEC_MAX_DATA,
    A4_GROUPS = (A4_MAX_BYTES + A4_GROUP_BYTES - 1) / A4_GROUP_BYTES,
    A4_SYMBOLS = A4_FEC_MAX_DATA + A4_FEC_PARITY,
    A4_MAGIC = 0x5634, A4_VERSION = 2,
    A4_STRIPE = 1, A4_MIRROR = 2,
};

typedef struct {
    uint32_t session, frame_id;
    uint16_t epoch;
    uint8_t mode;
} a4_key_t;

typedef enum { A4_REJECT, A4_DUPLICATE, A4_STORED } a4_result_t;

// Allocate each workspace once (e.g. PSRAM), never on the embedded task stack.
// Only the masks and descriptors are reset between frames.
typedef struct {
    a4_key_t key;
    uint32_t crc;
    uint16_t length, mv;
    uint32_t seen[A4_GROUPS];
    a4_fec_shard_t data[A4_GROUPS][A4_SYMBOLS];
    bool sending, closed;
} a4_frame_t;

uint32_t a4_crc32(const uint8_t *bytes, size_t length);
unsigned a4_slot_count(size_t length, unsigned mode);
bool a4_prepare(a4_frame_t *tx, a4_key_t key, const uint8_t *jpeg, size_t length, uint16_t mv);
// Slot and lane are zero based. False includes an idle B lane in a short stripe.
bool a4_emit(const a4_frame_t *tx, unsigned slot, unsigned lane, uint8_t out[A4_PACKET]);

// Authorize one exact frame from an external sync decision. Packets cannot
// autonomously switch sessions, change modes or advance to a newer frame.
bool a4_begin(a4_frame_t *rx, a4_key_t expected);
a4_result_t a4_accept(a4_frame_t *rx, unsigned lane, const uint8_t *packet, size_t size);
// Called once on the slot deadline. No output bytes are written on failure.
bool a4_finish(a4_frame_t *rx, uint8_t *out, size_t capacity);
