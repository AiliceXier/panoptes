#include "../prototype/a4_fec.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

typedef a4_fec_shard_t group_t[A4_FEC_MAX_DATA + A4_FEC_PARITY];

static void known_vectors(void)
{
    // Identity columns expose each coefficient, including reduction at i=8.
    static const uint8_t powers[] = {
        1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80,
        0x1d, 0x3a, 0x74, 0xe8, 0xcd, 0x87, 0x13, 0x26
    };
    group_t group = {0};
    for (unsigned i = 0; i < 16; i++) {
        group[i][i] = 1;
        group[i][16] = (uint8_t)i;
        group[i][17] = 0xff;
    }
    assert(a4_fec_encode(group, 16));
    for (unsigned i = 0; i < 16; i++) {
        assert(group[16][i] == 1);
        assert(group[17][i] == powers[i]);
    }
    assert(group[16][16] == 0 && group[17][16] == 0x7b);
    assert(group[16][17] == 0 && group[17][17] == 0x6a);

    // Decode externally supplied parity without relying on the encoder.
    a4_fec_shard_t small[6] = {{0x80}, {0}, {0x53}, {0}, {0x98}, {0xd0}};
    assert(a4_fec_recover(small, 4, 0x0a));
    assert(small[1][0] == 0x81 && small[3][0] == 0xca);
}

static void invalid_inputs(void)
{
    group_t group, copy;
    memset(group, 0x5a, sizeof(group));
    memcpy(copy, group, sizeof(copy));
    assert(!a4_fec_encode(NULL, 1));
    assert(!a4_fec_recover(NULL, 1, 0));
    const unsigned bad_counts[] = {0, A4_FEC_MAX_DATA + 1, UINT_MAX};
    for (unsigned i = 0; i < sizeof(bad_counts) / sizeof(*bad_counts); i++) {
        assert(!a4_fec_encode(group, bad_counts[i]));
        assert(!a4_fec_recover(group, bad_counts[i], 1));
    }
    assert(!a4_fec_recover(group, 16, UINT32_C(1) << 31));
    assert(!a4_fec_recover(group, 16, UINT32_MAX));
    assert(!memcmp(group, copy, sizeof(group)));
}

static void check_repair(group_t original, unsigned k, uint32_t mask)
{
    group_t damaged;
    memcpy(damaged, original, sizeof(damaged));
    for (unsigned i = 0; i < k + 2; i++) {
        if (mask & (UINT32_C(1) << i)) {
            for (unsigned j = 0; j < A4_FEC_BYTES; j++) damaged[i][j] ^= 0xff;
        }
    }
    assert(a4_fec_recover(damaged, k, mask));
    assert(!memcmp(damaged, original, sizeof(damaged)));
}

int main(void)
{
    known_vectors();
    invalid_inputs();
    unsigned singles = 0, doubles = 0, triples = 0;
    uint32_t seed = 1234567;
    for (unsigned k = 1; k <= A4_FEC_MAX_DATA; k++) {
        group_t group, copy;
        memset(group, 0xa5, sizeof(group));
        for (unsigned i = 0; i < k; i++) {
            for (unsigned j = 0; j < A4_FEC_BYTES; j++) {
                seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
                group[i][j] = (uint8_t)(seed >> 24);
            }
        }
        // Vary the length of the caller-padded last shard.
        memset(group[k - 1] + 13 * k, 0, A4_FEC_BYTES - 13 * k);
        memcpy(copy, group, sizeof(copy));
        assert(a4_fec_encode(group, k));
        assert(!memcmp(group, copy, k * sizeof(*group)));
        memcpy(copy, group, sizeof(copy));
        check_repair(group, k, 0);
        unsigned count = k + 2;
        assert(!a4_fec_recover(group, k, (UINT32_C(1) << count) | 1));
        assert(!a4_fec_recover(group, k, (UINT32_C(1) << count) - 1));
        assert(!memcmp(group, copy, sizeof(group)));
        for (unsigned a = 0; a < count; a++) {
            uint32_t one = UINT32_C(1) << a;
            check_repair(group, k, one);
            singles++;
            for (unsigned b = a + 1; b < count; b++) {
                uint32_t two = one | (UINT32_C(1) << b);
                check_repair(group, k, two);
                doubles++;
                for (unsigned c = b + 1; c < count; c++) {
                    assert(!a4_fec_recover(group, k, two | (UINT32_C(1) << c)));
                    assert(!memcmp(group, copy, sizeof(group)));
                    triples++;
                }
            }
        }
    }
    printf("A4 FEC passed: %u single and %u double erasures recovered, "
           "%u triple erasures rejected unchanged\n", singles, doubles, triples);
}
