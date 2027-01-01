#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/wire.h"
#include "../main/fhss.h"

static uint8_t source[MAX_JPEG], output[MAX_JPEG + 1];
static video_packet_t packets[MAX_PARTS + 1];

static unsigned split(unsigned length, uint32_t id)
{
    unsigned count = part_count(length);
    video_packet_t base = {.magic = VIDEO_MAGIC, .version = VIDEO_VERSION, .session = 123,
                           .frame_id = id, .crc32 = 0x12345678, .jpeg_len = length};
    packets[count] = base;
    packets[count].part = count;
    for (unsigned i = 0; i < count; i++) {
        packets[i] = base;
        packets[i].part = i;
        unsigned size = length-i*CHUNK;
        if (size > CHUNK) size = CHUNK;
        memcpy(packets[i].data, source+i*CHUNK, size);
        xor_bytes(packets[count].data, packets[i].data, CHUNK);
    }
    return count;
}

static void check_size(unsigned size)
{
    unsigned n = split(size, 11);
    for (unsigned lost = 0; lost <= n; lost++) {
        memset(output, 0xa5, sizeof(output));
        assembly_t frame = {.jpeg = output};
        unsigned completed = 0;
        for (int i = (int)n; i >= 0; i--) {
            if ((unsigned)i == lost) continue;
            completed += assemble(&frame, &packets[i]);
            completed += assemble(&frame, &packets[i]);
        }
        assert(completed == 1 && memcmp(source, output, size) == 0 && output[size] == 0xa5);
        assert(frame.counts.assembled == 1 && frame.counts.partial_abandoned == 0);
        assert(frame.counts.xor_repaired == (lost < n));
    }
}

static void check_fragment_progress(void)
{
    unsigned count = split(3 * CHUNK, 32);
    assembly_t frame = {.jpeg = output};
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_IGNORED);

    // An older burst uses this same frequency every 16 frames.
    video_packet_t tail = packets[count];
    tail.frame_id -= 16;
    assert(assemble_fragment(&frame, &tail) == FRAGMENT_IGNORED);
    tail = packets[count];
    tail.crc32++;
    assert(assemble_fragment(&frame, &tail) == FRAGMENT_IGNORED);
    assert(frame.received == 1 && !frame.has_parity);

    assert(assemble_fragment(&frame, &packets[count]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &packets[count]) == FRAGMENT_IGNORED);
    assert(assemble_fragment(&frame, &packets[1]) == FRAME_READY);
    assert(assemble_fragment(&frame, &packets[2]) == FRAGMENT_IGNORED);
    assert(memcmp(source, output, frame.length) == 0);
}

static void check_delayed_previous_session(void)
{
    assembly_t frame = {.jpeg = output};
    unsigned count = split(CHUNK, 16);
    video_packet_t old_tail = packets[count];
    old_tail.session = 0;
    assert(assemble_fragment(&frame, &old_tail) == FRAME_READY);

    // Frame 0 after restart is on the same channel as frame 16 before restart.
    split(2 * CHUNK, 0);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &old_tail) == FRAGMENT_IGNORED);
    assert(assemble_fragment(&frame, &packets[1]) == FRAME_READY);
    assert(memcmp(source, output, 2 * CHUNK) == 0);

    // Remember the retired session on later frames, then accept a third boot.
    split(2 * CHUNK, 16);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &old_tail) == FRAGMENT_IGNORED);
    packets[0].session = 456;
    packets[0].frame_id = 0;
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(frame.session == 456 && frame.frame_id == 0);
}

// The transmitter emits a short burst 2 ms into each slot. A missed burst cannot
// be picked up later in that slot, even if the receiver then retunes correctly.
typedef struct {
    fhss_rx_t rx;
    int64_t now, last_progress;
    unsigned mhz;
} hop_sim_t;

static bool simulate_hop(hop_sim_t *sim, uint32_t id, unsigned period_us, bool muted)
{
    unsigned tx_mhz = fhss_mhz(id);
    unsigned duration = period_us + 1000 * (id % 3);
    bool received = false;
    for (unsigned t = 0; t < duration; t += 1000) {
        int64_t now = sim->now + t;
        if (t == 2000 && !muted && sim->mhz == tx_mhz) {
            video_packet_t p = {.frame_id = id, .session = 1, .jpeg_len = 4};
            sim->mhz = fhss_on_fragment(&sim->rx, &p, true, now);
            sim->last_progress = now;
            received = true;
        } else {
            sim->mhz = fhss_on_silence(&sim->rx, sim->mhz, now, now - sim->last_progress);
        }
    }
    sim->now += duration;
    return received;
}

static void check_blocked_channels(uint16_t blocked, unsigned phase,
                                   unsigned period_us, unsigned block_start)
{
    hop_sim_t sim = {.mhz = fhss_mhz(0)};
    int64_t first = -1;
    unsigned steady = 0, available = 0, restored = 0;
    for (unsigned i = 0; i < 352; i++) {
        uint32_t id = i + phase;
        bool muted = i >= block_start && i < 320 && (blocked & (1u << (id % 16)));
        bool received = simulate_hop(&sim, id, period_us, muted);
        if (received && first < 0) first = sim.last_progress;
        if (i >= 192 && i < 320) {
            steady += received;
            available += !muted;
        }
        if (i >= 320) restored += received;
    }
    assert(first >= 0 && first < 5000000);
    assert(steady == available); // all usable slots over eight sweeps
    assert(restored == 32 && sim.rx.suspect_slots == 0);
}

static void check_full_outage(unsigned phase, unsigned period_us)
{
    hop_sim_t sim = {.mhz = fhss_mhz(0)};
    for (unsigned i = 0; i < 32; i++) simulate_hop(&sim, i + phase, period_us, false);
    uint32_t id = 32 + phase;
    int64_t end = sim.now + 10000000;
    while (sim.now < end) simulate_hop(&sim, id++, period_us, true);
    int64_t resume = sim.now;
    while (!simulate_hop(&sim, id++, period_us, false)) assert(sim.now - resume < 5000000);
    assert(sim.last_progress - resume < 5000000);
    for (unsigned i = 0; i < 32; i++) assert(simulate_hop(&sim, id++, period_us, false));
}

static void check_first_miss(uint32_t start, unsigned period_us, unsigned missing)
{
    hop_sim_t sim = {.mhz = fhss_mhz(0)};
    uint32_t id = start;
    for (unsigned i = 0; i < 64; i++) simulate_hop(&sim, id++, period_us, false);
    assert(sim.rx.suspect_slots == 0 && sim.mhz == fhss_mhz(id));
    for (unsigned i = 0; i < missing; i++) {
        assert(!simulate_hop(&sim, id++, period_us, true));
    }
    // The first usable burst after a surprise loss must suffice, even if it
    // ends before the long search would have begun.
    for (unsigned i = 0; i < 32; i++) assert(simulate_hop(&sim, id++, period_us, false));
    assert(sim.rx.suspect_slots == 0);
}

static void check_probe_guards(void)
{
    fhss_rx_t rx = {0};
    video_packet_t p = {.frame_id = 16, .session = 1, .jpeg_len = 4};
    unsigned expected = fhss_on_fragment(&rx, &p, true, 0);
    assert(fhss_on_silence(&rx, expected, 250000, 250000) == expected);
    assert(rx.suspect_slots == 0);

    // Both frequencies were missed before; a late scheduler poll cannot skip
    // the second probe immediately after selecting it.
    rx.suspect_slots = (1u << 1) | (1u << 2);
    unsigned second = fhss_on_silence(&rx, expected, 260000, 260000);
    assert(second == fhss_mhz(18));
    assert(fhss_on_silence(&rx, second, 261000, 261000) == second);
    p.frame_id = 18;
    assert(fhss_on_fragment(&rx, &p, true, 262000) == fhss_mhz(19));
    assert(rx.suspect_slots == (1u << 1));
    p.session++;
    fhss_on_fragment(&rx, &p, true, 262500);
    assert(rx.suspect_slots == 0);
}

static void check_first_miss_guards(void)
{
    fhss_rx_t rx = {0};
    video_packet_t p = {.session = 1, .jpeg_len = CHUNK};
    unsigned expected = 0;
    for (unsigned i = 0; i <= 3; i++) {
        p.frame_id = i;
        expected = fhss_on_fragment(&rx, &p, true, i * 100000);
    }
    const fhss_rx_t steady = rx;
    assert(fhss_on_silence(&rx, expected, 474999, 174999) == expected);
    assert(fhss_on_silence(&rx, expected, 475000, 175000) == fhss_mhz(5));
    unsigned third = fhss_on_silence(&rx, fhss_mhz(5), 575000, 275000);
    assert(third == fhss_mhz(6));
    assert(fhss_on_silence(&rx, third, 680000, 380000) == third);

    // Don't carry confidence across a restart, a gap, a late first fragment
    // or a camera slowdown. A late but valid burst can still arrive.
    const struct { uint32_t session, frame_id; unsigned part; int64_t now; } faults[] = {
        {2, 4, 0, 400000}, {1, 5, 0, 500000}, {1, 4, 1, 400000}, {1, 4, 0, 450000},
    };
    for (unsigned i = 0; i < sizeof(faults)/sizeof(*faults); i++) {
        rx = steady;
        p.session = faults[i].session;
        p.frame_id = faults[i].frame_id;
        p.part = faults[i].part;
        int64_t now = faults[i].now;
        expected = fhss_on_fragment(&rx, &p, true, now);
        assert(fhss_on_silence(&rx, expected, now + 200000, 200000) == expected);
    }
}

static void check_lost_tail(void)
{
    fhss_rx_t rx = {0};
    video_packet_t p = {.frame_id = UINT32_MAX, .session = 0, .jpeg_len = 2 * CHUNK};
    unsigned here = fhss_on_fragment(&rx, &p, false, 5000);
    assert(here == fhss_mhz(UINT32_MAX));
    assert(fhss_on_silence(&rx, here, 14000, 9000) == here);
    assert(fhss_on_silence(&rx, here, 14001, 9001) == fhss_mhz(0));
}

int main(void)
{
    for (unsigned i = 0; i < sizeof(source); i++) source[i] = (uint8_t)(17*i + i/251);
    unsigned lengths[] = {4, CHUNK-1, CHUNK, CHUNK+1, 5000, MAX_JPEG};
    for (unsigned i = 0; i < sizeof(lengths)/sizeof(*lengths); i++) check_size(lengths[i]);
    check_fragment_progress();
    check_delayed_previous_session();
    check_lost_tail();
    check_probe_guards();
    check_first_miss_guards();
    unsigned periods[] = {66000, 80000, 100000};
    for (unsigned r = 0; r < sizeof(periods) / sizeof(*periods); r++) {
        for (unsigned phase = 0; phase < FHSS_CHANNEL_COUNT; phase++) {
            check_full_outage(phase, periods[r]);
            for (unsigned missing = 1; missing <= 2; missing++) {
                check_first_miss(phase, periods[r], missing);
                check_first_miss(UINT32_MAX - 64 - phase, periods[r], missing);
            }
            check_blocked_channels(0, phase, periods[r], 0);
            check_blocked_channels(1u << phase, phase, periods[r], 0);
            for (unsigned slot = 0; slot < FHSS_CHANNEL_COUNT; slot++) {
                uint16_t pair = (1u << slot) | (1u << ((slot + 1) % FHSS_CHANNEL_COUNT));
                check_blocked_channels(pair, phase, periods[r], 0);
                check_blocked_channels(pair, phase, periods[r], 64);
            }
        }
    }
    assembly_t frame = {.jpeg = output};
    unsigned n = split(900, UINT32_MAX);
    for (unsigned i = 2; i <= n; i++) assert(!assemble(&frame, &packets[i]));
    assert(!frame.complete);
    n = split(440, 0);
    for (unsigned i = 0; i < n; i++) assemble(&frame, &packets[i]);
    assert(frame.complete && memcmp(output, source, 440) == 0);
    assert(frame.counts.partial_abandoned == 1 && frame.counts.assembled == 1);
    assert(frame.counts.xor_repaired == 0);
    packets[0].frame_id = UINT32_MAX;
    assert(!assemble(&frame,&packets[0]) && frame.frame_id == 0);
    packets[0].session++;
    assert(!assemble(&frame,&packets[0]) && frame.frame_id == UINT32_MAX);
    assert(frame.counts.partial_abandoned == 1 && frame.counts.assembled == 1);
    packets[0].jpeg_len = UINT16_MAX;
    assert(!valid_packet(&packets[0]));
    puts("PASS: assembly, restart, wrap, lost tail and blocked-channel FHSS recovery");
}
