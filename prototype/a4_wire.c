#include "a4_wire.h"
#include <string.h>

_Static_assert(A4_HEADER + A4_FEC_BYTES == A4_PACKET, "v2 packet size");
_Static_assert(A4_SYMBOLS <= 31 && A4_GROUPS <= 256, "masks and headers");

// CRC-32/ISO-HDLC, reflected polynomial 0xedb88320, 64 bytes of lookup data.
static uint32_t crc_update(uint32_t crc, const uint8_t *bytes, size_t length)
{
    static const uint32_t table[] = {
        0, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
    };
    for (size_t i = 0; i < length; i++) {
        crc ^= bytes[i];
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return crc;
}

uint32_t a4_crc32(const uint8_t *bytes, size_t length)
{
    return ~crc_update(UINT32_MAX, bytes, length);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v);
    put16(p + 2, (uint16_t)(v >> 16));
}

static uint16_t get16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | ((uint32_t)get16(p + 2) << 16);
}

static unsigned groups(size_t length)
{
    return (unsigned)((length + A4_GROUP_BYTES - 1) / A4_GROUP_BYTES);
}

static unsigned parts(size_t length)
{
    return (unsigned)((length + A4_FEC_BYTES - 1) / A4_FEC_BYTES);
}

// Split pairs as evenly as possible while keeping at most one odd group.
// For 56 data symbols this yields 14+14+14+14 rather than 16+16+16+8.
// Consecutive two-lane losses then land in different groups for longer.
typedef struct {
    unsigned count, base, extra_pairs, odd;
} layout_t;

static layout_t layout(size_t length)
{
    unsigned k = parts(length), n = groups(length);
    return (layout_t){n, 2 * ((k / 2) / n), (k / 2) % n, k % 2};
}

static unsigned group_size(layout_t l, unsigned g)
{
    return l.base + 2 * (g < l.extra_pairs) + (l.odd && g == l.extra_pairs);
}

static unsigned group_bytes(size_t remaining, unsigned k)
{
    return remaining < k * A4_FEC_BYTES ? (unsigned)remaining : k * A4_FEC_BYTES;
}

static bool valid_mode(unsigned mode)
{
    return mode == A4_STRIPE || mode == A4_MIRROR;
}

unsigned a4_slot_count(size_t length, unsigned mode)
{
    if (!valid_mode(mode) || !length || length > A4_MAX_BYTES) return 0;
    unsigned n = parts(length) + A4_FEC_PARITY * groups(length);
    return mode == A4_STRIPE ? (n + 1) / 2 : n;
}

bool a4_prepare(a4_frame_t *tx, a4_key_t key, const uint8_t *jpeg, size_t length, uint16_t mv)
{
    if (!tx) return false;
    tx->closed = true; // An invalid replacement must not re-emit the last frame.
    if (!jpeg || !a4_slot_count(length, key.mode)) return false;
    tx->key = key;
    tx->crc = a4_crc32(jpeg, length);
    tx->length = (uint16_t)length;
    tx->mv = mv;
    layout_t l = layout(length);
    unsigned offset = 0;
    for (unsigned g = 0; g < l.count; g++) {
        unsigned k = group_size(l, g), n = group_bytes(length - offset, k);
        // Treat the whole group as bytes, including the partially filled final shard.
        uint8_t *dst = (uint8_t *)&tx->data[g];
        memcpy(dst, jpeg + offset, n);
        offset += n;
        memset(dst + n, 0, k * A4_FEC_BYTES - n);
        if (!a4_fec_encode(tx->data[g], k)) return false;
    }
    tx->sending = true;
    tx->closed = false;
    return true;
}

bool a4_emit(const a4_frame_t *tx, unsigned slot, unsigned lane, uint8_t out[A4_PACKET])
{
    if (!tx || !out || tx->closed || !tx->sending || lane > 1 ||
        slot >= a4_slot_count(tx->length, tx->key.mode)) return false;
    // All groups have at least (base + parity) symbols. Visit each once
    // per round, then visit only the groups with remaining symbols.
    layout_t l = layout(tx->length);
    unsigned width = tx->key.mode == A4_STRIPE ? 2 : 1;
    unsigned common = (l.base + A4_FEC_PARITY) / width;
    unsigned g, round;
    if (slot < common * l.count) {
        g = slot % l.count;
        round = slot / l.count;
    } else {
        g = slot - common * l.count;
        round = common;
        if (g >= l.extra_pairs + l.odd) {
            g -= l.extra_pairs + l.odd; // Last mirror round: full pairs only.
            round++;
        }
    }
    unsigned symbol = round * width + (width == 2 ? lane : 0);
    if (g >= l.count || symbol >= group_size(l, g) + A4_FEC_PARITY) return false;
    put16(out, A4_MAGIC);
    out[2] = A4_VERSION;
    out[3] = tx->key.mode;
    put32(out + 4, tx->key.session);
    put32(out + 8, tx->key.frame_id);
    put32(out + 12, tx->crc);
    put16(out + 16, tx->length);
    put16(out + 18, tx->mv);
    out[20] = (uint8_t)g;
    out[21] = (uint8_t)symbol;
    put16(out + 22, tx->key.epoch);
    memcpy(out + A4_HEADER, tx->data[g][symbol], A4_FEC_BYTES);
    return true;
}

bool a4_begin(a4_frame_t *rx, a4_key_t expected)
{
    if (!rx) return false;
    rx->closed = !valid_mode(expected.mode);
    rx->sending = false;
    rx->key = expected;
    rx->length = 0;
    rx->mv = 0;
    rx->crc = 0;
    memset(rx->seen, 0, sizeof(rx->seen));
    return !rx->closed;
}

a4_result_t a4_accept(a4_frame_t *rx, unsigned lane, const uint8_t *p, size_t size)
{
    if (!rx || rx->closed || rx->sending || !valid_mode(rx->key.mode) || !p || size != A4_PACKET || lane > 1 ||
        get16(p) != A4_MAGIC || p[2] != A4_VERSION || p[3] != rx->key.mode ||
        get32(p + 4) != rx->key.session || get32(p + 8) != rx->key.frame_id ||
        get16(p + 22) != rx->key.epoch) return A4_REJECT;
    unsigned g = p[20], symbol = p[21];
    uint16_t length = get16(p + 16), mv = get16(p + 18);
    uint32_t crc = get32(p + 12);
    if (!length || g >= groups(length) ||
        symbol >= group_size(layout(length), g) + A4_FEC_PARITY ||
        (rx->key.mode == A4_STRIPE && (symbol & 1u) != lane)) return A4_REJECT;
    if (!rx->length) {
        rx->length = length;
        rx->crc = crc;
        rx->mv = mv;
    } else if (length != rx->length || crc != rx->crc || mv != rx->mv) return A4_REJECT;

    uint32_t bit = UINT32_C(1) << symbol;
    if (rx->seen[g] & bit)
        return memcmp(rx->data[g][symbol], p + A4_HEADER, A4_FEC_BYTES) ? A4_REJECT : A4_DUPLICATE;
    memcpy(rx->data[g][symbol], p + A4_HEADER, A4_FEC_BYTES);
    rx->seen[g] |= bit;
    return A4_STORED;
}

bool a4_finish(a4_frame_t *rx, uint8_t *out, size_t capacity)
{
    if (!rx || rx->closed || rx->sending) return false;
    rx->closed = true;
    if (!out || !rx->length || capacity < rx->length) return false;
    uint32_t crc = UINT32_MAX;
    layout_t l = layout(rx->length);
    unsigned remaining = rx->length;
    for (unsigned g = 0; g < l.count; g++) {
        unsigned k = group_size(l, g), n = group_bytes(remaining, k);
        remaining -= n;
        uint32_t data = (UINT32_C(1) << k) - 1;
        if ((rx->seen[g] & data) != data) {
            uint32_t all = (UINT32_C(1) << (k + A4_FEC_PARITY)) - 1;
            if (!a4_fec_recover(rx->data[g], k, all & ~rx->seen[g])) return false;
        }
        crc = crc_update(crc, (const uint8_t *)&rx->data[g], n);
    }
    if (~crc != rx->crc) return false;
    // No partial or corrupt frame can escape to the display queue.
    remaining = rx->length;
    for (unsigned g = 0; g < l.count; g++) {
        unsigned n = group_bytes(remaining, group_size(l, g));
        memcpy(out, rx->data[g], n);
        remaining -= n;
        out += n;
    }
    return true;
}
