// Deterministic host fault injection. Both schedules use exactly the same v2
// packets, loss duration and receiver. No RF timing or display measurements.
#include "../prototype/a4_wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_SLOTS = A4_GROUPS * A4_SYMBOLS };
typedef struct {
    uint8_t bytes[2][A4_PACKET];
    bool valid[2];
} slot_t;

static a4_frame_t tx, rx;
static uint8_t source[A4_MAX_BYTES], result[A4_MAX_BYTES];
static slot_t packets[MAX_SLOTS];
static unsigned interleaved[MAX_SLOTS], grouped[MAX_SLOTS];
static unsigned slots;

static void require(bool condition)
{
    if (!condition) {
        fputs("Invalid test schedule or corrupt frame returned\n", stderr);
        exit(1);
    }
}

static void schedule(unsigned length, unsigned mode)
{
    a4_key_t key = {.mode = (uint8_t)mode, .session = 1, .epoch = 1, .frame_id = 42};
    require(a4_prepare(&tx, key, source, length, 3800));
    slots = a4_slot_count(length, mode);
    require(slots > 0 && slots <= MAX_SLOTS);
    for (unsigned slot = 0; slot < slots; slot++) {
        interleaved[slot] = slot;
        for (unsigned lane = 0; lane < 2; lane++)
            packets[slot].valid[lane] = a4_emit(&tx, slot, lane, packets[slot].bytes[lane]);
        require(packets[slot].valid[0]);
    }
    // Stable by group, preserving the order within each group and the A/B pair.
    unsigned next = 0;
    for (unsigned g = 0; g < A4_GROUPS; g++)
        for (unsigned i = 0; i < slots; i++)
            if (packets[i].bytes[0][20] == g) grouped[next++] = i;
    require(next == slots);
}

static bool replay(const unsigned *order, unsigned start, unsigned burst, unsigned muted)
{
    require(a4_begin(&rx, tx.key));
    for (unsigned i = 0; i < slots; i++) {
        if (i >= start && i < start + burst) continue;
        const slot_t *s = &packets[order[i]];
        for (unsigned lane = 0; lane < 2; lane++) {
            if (lane == muted || !s->valid[lane]) continue;
            a4_result_t r = a4_accept(&rx, lane, s->bytes[lane], A4_PACKET);
            require(r == A4_STORED || (tx.key.mode == A4_MIRROR && lane == 1 && r == A4_DUPLICATE));
        }
    }
    if (!a4_finish(&rx, result, sizeof(result))) return false;
    require(rx.length == tx.length && !memcmp(source, result, tx.length));
    return true;
}

static void compare(unsigned length, unsigned mode)
{
    schedule(length, mode);
    require(replay(interleaved, 0, 0, 2));
    bool no_a = replay(interleaved, 0, 0, 0);
    bool no_b = replay(interleaved, 0, 0, 1);
    printf("%s bytes=%u slots=%u restored_without_A=%u restored_without_B=%u\n",
           mode == A4_STRIPE ? "stripe" : "mirror", length, slots, (unsigned)no_a, (unsigned)no_b);
    if (mode == A4_MIRROR) require(no_a && no_b);
    if (length == 12500 && mode == A4_STRIPE) require(!no_a && !no_b && slots == 32);
    puts("burst_slots  starts  grouped_ok  interleaved_ok");
    for (unsigned burst = 1; burst <= 5 && burst <= slots; burst++) {
        unsigned starts = slots - burst + 1, original = 0, improved = 0;
        for (unsigned i = 0; i < starts; i++) {
            original += replay(grouped, i, burst, 2);
            improved += replay(interleaved, i, burst, 2);
        }
        printf("%11u %7u %11u %15u\n", burst, starts, original, improved);
        if (length == 12500 && mode == A4_STRIPE) {
            const unsigned expected[][2] = {{32, 32}, {3, 31}, {0, 30}, {0, 29}, {0, 0}};
            require(original == expected[burst-1][0] && improved == expected[burst-1][1]);
        }
    }
}

int main(int argc, char **argv)
{
    char *end = NULL;
    long length = argc == 2 ? strtol(argv[1], &end, 10) : 12500;
    if (argc > 2 || (end && *end) || length < 1 || length > A4_MAX_BYTES) {
        fputs("Usage: a4-burst [frame_bytes 1..65535]\n", stderr);
        return 2;
    }
    for (unsigned i = 0; i < (unsigned)length; i++) source[i] = (uint8_t)(i * 29 + (i >> 8));
    puts("HOST MODEL: one contiguous two-lane outage per frame, all non-wrapping start positions");
    compare((unsigned)length, A4_STRIPE);
    compare((unsigned)length, A4_MIRROR);
    return 0;
}
