#include "../prototype/a4_wire.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

static a4_frame_t tx, rx;
static uint8_t image[A4_MAX_BYTES], output[A4_MAX_BYTES + 2];
static const a4_key_t key = {0x12345678, 0x89abcdef, 0x1204, A4_STRIPE};

static void begin(unsigned length, unsigned mode)
{
    a4_key_t expected = key;
    expected.mode = (uint8_t)mode;
    assert(a4_prepare(&tx, expected, image, length, 3720));
    assert(a4_begin(&rx, expected));
}

static void finish(unsigned length, size_t capacity, bool success)
{
    memset(output, 0xa5, sizeof(output));
    assert(a4_finish(&rx, output + 1, capacity) == success);
    assert(rx.closed);
    assert(output[0] == 0xa5);
    if (success) assert(!memcmp(output + 1, image, length));
    // Includes both the end guard and any capacity beyond the actual JPEG.
    for (size_t i = success ? length + 1 : 1; i < sizeof(output); i++) {
        assert(output[i] == 0xa5);
    }
}

static void known_packet(void)
{
    static const uint8_t header[] = {
        0x34, 0x56, 2, 1, 0x78, 0x56, 0x34, 0x12, 0xef, 0xcd, 0xab, 0x89,
        0x26, 0x39, 0xf4, 0xcb, 9, 0, 0x88, 0x0e, 0, 0, 4, 0x12
    };
    assert(A4_HEADER == sizeof(header) && A4_PACKET == 248);
    memcpy(image, "123456789", 9);
    assert(a4_crc32(image, 9) == UINT32_C(0xcbf43926));
    assert(a4_crc32(image, 0) == 0);
    begin(9, A4_STRIPE);
    uint8_t packet[A4_PACKET];
    assert(a4_emit(&tx, 0, 0, packet));
    assert(!memcmp(packet, header, sizeof(header)));
    assert(!memcmp(packet + A4_HEADER, image, 9));
    for (unsigned i = A4_HEADER + 9; i < A4_PACKET; i++) assert(!packet[i]);
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_STORED);
    packet[A4_HEADER] ^= 0x80; // A conflicting duplicate cannot replace valid bytes.
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    packet[A4_HEADER] ^= 0x80;
    finish(9, A4_MAX_BYTES, true);
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    finish(9, 9, false);
}

// Derive the complete schedule independently from the documented round order.
// Deliver groups, rounds and lanes in reverse, with both mirror copies.
static void round_trip(unsigned length, unsigned mode)
{
    begin(length, mode);
    unsigned data = (length + 223) / 224;
    unsigned groups = (data + 15) / 16;
    // Distribute pairs round-robin to obtain group lengths independently of
    // the encoder's arithmetic. The JPEG itself remains in contiguous runs.
    unsigned sizes[A4_GROUPS] = {0}, start[A4_GROUPS] = {0};
    for (unsigned i = 0; i < data; i++) sizes[(i / 2) % groups]++;
    for (unsigned g = 1; g < groups; g++) start[g] = start[g - 1] + sizes[g - 1];
    unsigned symbols = data + groups * 2;
    unsigned width = mode == A4_STRIPE ? 2 : 1;
    unsigned slot = (symbols + width - 1) / width;
    assert(a4_slot_count(length, mode) == slot);
    uint8_t packet[A4_PACKET], other[A4_PACKET] = {0};
    assert(!a4_emit(&tx, slot, 0, packet));
    for (unsigned round = 18 / width; round-- > 0;) {
        for (unsigned g = groups; g-- > 0;) {
            unsigned k = sizes[g];
            if (round * width >= k + 2) continue;
            assert(slot > 0);
            slot--;
            for (unsigned lane = 2; lane-- > 0;) {
                unsigned part = round * width + (width == 2 ? lane : 0);
                bool active = a4_emit(&tx, slot, lane, packet);
                assert(active == (part < k + 2));
                if (!active) continue;
                assert(packet[3] == mode && packet[20] == g && packet[21] == part);
                if (part < k) {
                    unsigned offset = (start[g] + part) * 224;
                    for (unsigned j = 0; j < 224; j++) {
                        uint8_t expected = offset + j < length ? image[offset + j] : 0;
                        assert(packet[24 + j] == expected);
                    }
                }
                bool duplicate = mode == A4_MIRROR && lane == 0;
                if (duplicate) assert(!memcmp(packet, other, sizeof(packet)));
                else memcpy(other, packet, sizeof(packet));
                a4_result_t result = a4_accept(&rx, lane, packet, sizeof(packet));
                assert(result == (duplicate ? A4_DUPLICATE : A4_STORED));
                assert(a4_accept(&rx, lane, packet, sizeof(packet)) == A4_DUPLICATE);
            }
        }
    }
    assert(slot == 0);
    for (unsigned g = 0; g < groups; g++) {
        assert(rx.seen[g] == (UINT32_C(1) << (sizes[g] + 2)) - 1);
    }
    finish(length, length, true);
}

static void invalid_inputs(void)
{
    a4_key_t bad = key;
    bad.mode = 0xff;
    uint8_t packet[A4_PACKET];
    assert(!a4_prepare(NULL, key, image, 1, 0));
    assert(!a4_prepare(&tx, key, NULL, 1, 0));
    assert(!a4_prepare(&tx, bad, image, 1, 0));
    assert(!a4_begin(NULL, key) && !a4_begin(&rx, bad));
    assert(!a4_slot_count(1, 0) && !a4_slot_count(1, 257));
    const size_t invalid[] = {0, 65536, SIZE_MAX};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        assert(!a4_slot_count(invalid[i], A4_MIRROR));
        assert(!a4_prepare(&tx, key, image, invalid[i], 0));
    }
    begin(1, A4_STRIPE);
    assert(!a4_emit(NULL, 0, 0, packet) && !a4_emit(&tx, 0, 0, NULL));
    assert(!a4_emit(&tx, UINT_MAX, 0, packet) && !a4_emit(&tx, 0, 2, packet));
    assert(!a4_emit(&rx, 0, 0, packet));
    assert(a4_emit(&tx, 0, 0, packet));
    assert(a4_accept(&tx, 0, packet, A4_PACKET) == A4_REJECT);
    assert(a4_accept(NULL, 0, packet, A4_PACKET) == A4_REJECT);
    assert(a4_accept(&rx, 0, NULL, A4_PACKET) == A4_REJECT);
    assert(a4_accept(&rx, 2, packet, A4_PACKET) == A4_REJECT);
    assert(a4_accept(&rx, 1, packet, A4_PACKET) == A4_REJECT);
    assert(a4_accept(&rx, 0, packet, 247) == A4_REJECT);
    assert(a4_accept(&rx, 0, packet, 249) == A4_REJECT);
    assert(a4_accept(&rx, 0, packet, SIZE_MAX) == A4_REJECT);
    assert(!a4_finish(NULL, output, sizeof(output)));
    finish(1, 1, false);
    assert(!a4_prepare(&tx, key, image, 0, 0));
    assert(!a4_emit(&tx, 0, 0, packet)); // Failed replacement invalidates stale TX.
    begin(1, A4_MIRROR);
    assert(a4_emit(&tx, 0, 1, packet));
    assert(a4_accept(&rx, 1, packet, sizeof(packet)) == A4_STORED);
    assert(!a4_finish(&rx, NULL, 1) && rx.closed);
    finish(1, 1, false);
}

static void sync_required(void)
{
    // Zero identifiers are legal. A zeroed workspace alone is not a sync grant.
    const a4_key_t zero = {.mode = A4_MIRROR};
    uint8_t packet[A4_PACKET];
    assert(a4_prepare(&tx, zero, image, 224, 0));
    assert(a4_emit(&tx, 0, 1, packet));
    memset(&rx, 0, sizeof(rx));
    packet[3] = 0;
    assert(a4_accept(&rx, 1, packet, A4_PACKET) == A4_REJECT);
    packet[3] = A4_MIRROR;
    assert(a4_accept(&rx, 1, packet, A4_PACKET) == A4_REJECT);
    assert(a4_begin(&rx, zero));
    assert(a4_accept(&rx, 1, packet, A4_PACKET) == A4_STORED);
    finish(224, 224, true);
}

static void bad_headers(void)
{
    begin(3585, A4_STRIPE);
    uint8_t packet[A4_PACKET];
    assert(a4_emit(&tx, 0, 0, packet));
    // Reject changes to the authorized key even before accepting a first shard.
    for (unsigned i = 0; i < A4_HEADER; i++) {
        if (i >= 12 && i < 22) continue;
        packet[i] ^= i == 3 ? 3 : 1;
        assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
        packet[i] ^= i == 3 ? 3 : 1;
    }
    packet[16] = packet[17] = 0;
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    assert(a4_emit(&tx, 0, 0, packet));
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_STORED);
    assert(a4_emit(&tx, 1, 0, packet)); // 17 shards split into 9 and 8.
    for (unsigned i = 12; i < 20; i++) {
        packet[i] ^= 2;
        assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
        packet[i] ^= 2;
    }
    packet[20] = 2;
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    packet[20] = 1;
    packet[21] = 10; // Group 1 has symbols 0..9 only.
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    packet[21] = 254;
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_REJECT);
    packet[21] = 0;
    assert(a4_accept(&rx, 0, packet, sizeof(packet)) == A4_STORED);
    finish(3585, 3585, false);
}

static void losses(unsigned mode, unsigned first, unsigned burst, bool success)
{
    // 56 data shards must split evenly (14/14/14/14), including late rounds.
    unsigned length = 12500;
    begin(length, mode);
    unsigned slots = a4_slot_count(length, mode);
    assert(slots == (mode == A4_STRIPE ? 32u : 64u));
    assert(first + burst <= slots);
    for (unsigned slot = 0; slot < slots; slot++) {
        if (slot >= first && slot < first + burst) continue;
        for (unsigned lane = 0; lane < 2; lane++) {
            if (mode == A4_MIRROR && lane == 0) continue; // Entire A link lost.
            uint8_t packet[A4_PACKET];
            assert(a4_emit(&tx, slot, lane, packet));
            assert(a4_accept(&rx, lane, packet, A4_PACKET) == A4_STORED);
        }
    }
    finish(length, length, success);
}

static void short_tail(unsigned missing, bool corrupt, size_t capacity)
{
    const unsigned length = 3585;
    begin(length, A4_STRIPE);
    for (unsigned slot = 0; slot < a4_slot_count(length, A4_STRIPE); slot++) {
        for (unsigned lane = 0; lane < 2; lane++) {
            uint8_t packet[A4_PACKET];
            if (!a4_emit(&tx, slot, lane, packet)) continue;
            // Last group has 8 data shards. Symbol 7 holds one real byte.
            if (packet[20] == 1 && packet[21] >= 7) {
                if (packet[21] < 7 + missing) continue;
                if (corrupt && packet[21] == 7 + missing) packet[A4_HEADER] ^= 1;
            }
            assert(a4_accept(&rx, lane, packet, A4_PACKET) == A4_STORED);
        }
    }
    finish(length, capacity, missing <= 2 && !corrupt && capacity >= length);
}

int main(void)
{
    known_packet();
    for (unsigned i = 0; i < sizeof(image); i++) image[i] = (uint8_t)(i * 67 + i / 13);
    invalid_inputs();
    sync_required();
    bad_headers();
    const unsigned sizes[] = {1, 223, 224, 225, 3583, 3584, 3585, 7168, 7169,
                              32767, 32768, 32769, 65534, 65535};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
        round_trip(sizes[i], A4_STRIPE);
        round_trip(sizes[i], A4_MIRROR);
    }
    // All possible data shard counts, with one byte in the final shard.
    for (unsigned k = 1; k <= 293; k++) {
        unsigned length = 224 * (k - 1) + 1;
        round_trip(length, A4_STRIPE);
        round_trip(length, A4_MIRROR);
    }
    for (unsigned missing = 0; missing <= 3; missing++) short_tail(missing, false, 3585);
    short_tail(0, true, 3585); // Data corruption detected by the whole-frame CRC.
    short_tail(2, true, 3585); // Corrupt Q used to repair missing data.
    short_tail(0, false, 3584);
    for (unsigned first = 0; first <= 32 - 4; first++) losses(A4_STRIPE, first, 4, true);
    losses(A4_STRIPE, 3, 5, false);
    for (unsigned first = 0; first <= 64 - 8; first++) losses(A4_MIRROR, first, 8, true);
    losses(A4_MIRROR, 3, 9, false);
    puts("A4 wire passed: packet layout, schedule, boundaries, erasures and CRC");
}
