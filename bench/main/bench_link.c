// Synthetic throughput fixture. No camera, display, A3 packets or reverse channel.
#include "bench_link.h"
#include "bench_radio.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

_Static_assert(A4_PACKET == 248 && A4_FEC_BYTES == 224 && A4_FEC_PARITY == 2 &&
               A4_FEC_MAX_DATA == 16, "update slot bitmaps when changing the layout");

static unsigned lanes(bench_config_t c) { return c.mode == 'A' ? 1 : c.mode == 'B' ? 2 : 3; }
static unsigned slots(bench_config_t c) { return c.mode == 'S' ? 32 : 64; }
static unsigned frames(bench_config_t c) { return c.seconds * 15 / (c.mode == 'S' ? 1 : 2); }

// Use rational absolute deadlines. Rounding each 1/15 s interval would drift.
static int64_t offset(bench_config_t c, unsigned id)
{
    return (int64_t)id * (c.mode == 'S' ? 1000000 : 2000000) / 15;
}

static unsigned mhz(bench_config_t c, unsigned id, unsigned lane)
{
    return 2405 + 5 * (((c.hop ? 7 * id : 0) + 8 * lane) % 16);
}

static bool tune(bench_config_t c, unsigned id)
{
    for (unsigned l = 0; l < 2; l++)
        if ((lanes(c) & (1u << l)) && !bench_radio_tune(l, mhz(c, id, l), !c.tx)) return false;
    return true;
}

static a4_key_t key(bench_config_t c, unsigned id)
{
    return (a4_key_t){.session = c.run, .frame_id = id, .epoch = (uint16_t)id,
                      .mode = c.mode == 'S' ? A4_STRIPE : A4_MIRROR};
}

// Fill or check the entire synthetic payload, independently of the wire CRC.
static bool pattern(bench_config_t c, unsigned id, uint8_t *buf)
{
    uint32_t x = c.run ^ (UINT32_C(0x9e3779b9) * (id + 1));
    for (unsigned i = 0; i < BENCH_BYTES; ++i) {
        x = 1664525u * x + 1013904223u;
        if (c.tx) buf[i] = x >> 24;
        else if (buf[i] != (x >> 24)) return false;
    }
    return true;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4; ++i) v |= (uint32_t)p[i] << (i * 8);
    return v;
}

// Fixture-only sync uses a full radio packet so both roles share one PHY setup.
// Its timing, including the extra air time, is counted in service_us.
static void sync_packet(bench_config_t c, unsigned id, unsigned phase, uint8_t *p)
{
    memset(p, 0, A4_PACKET);
    memcpy(p, "PB01", 4);
    put32(p + 4, c.run);
    put32(p + 8, id);
    put32(p + 12, phase);
    put32(p + 16, c.seconds);
    p[20] = c.mode;
    p[21] = c.hop;
    p[22] = slots(c);
    put32(p + 24, a4_crc32(p, 24));
}

static bool is_sync(bench_config_t c, const uint8_t *p)
{
    return !memcmp(p, "PB01", 4) && get32(p + 4) == c.run &&
           get32(p + 8) < frames(c) && get32(p + 12) < (unsigned)offset(c, 1) - 4000 &&
           get32(p + 16) == c.seconds && p[20] == c.mode && p[21] == c.hop &&
           p[22] == slots(c) && !p[23] && get32(p + 24) == a4_crc32(p, 24);
}

typedef struct { unsigned count, worst, skew; } timing_t;

static bool send_pair(unsigned mask, uint8_t data[2][A4_PACKET], timing_t *t)
{
    int64_t start = bench_now_us(), first = 0;
    for (unsigned l = 0; l < 2; ++l) {
        if (!(mask & (1u << l))) continue;
        if (!bench_radio_launch(l, data[l])) return false;
        int64_t now = bench_now_us();
        if (!l) first = now;
        else if (mask == 3 && now - first > t->skew) t->skew = (unsigned)(now - first);
    }
    // Never block waiting for A before SetTx on B. Finish both before reusing buffers.
    while (mask) {
        if (bench_now_us() - start > 5000) return false;
        for (unsigned l = 0; l < 2; ++l) {
            if (!(mask & (1u << l))) continue;
            bool done = false;
            if (!bench_radio_poll(l, &done)) return false;
            if (done) mask &= ~(1u << l);
        }
    }
    return true;
}

static bool transmit(bench_config_t c, a4_frame_t *f, uint8_t *buf, int64_t start)
{
    uint8_t packets[2][A4_PACKET];
    for (unsigned id = 0; id < frames(c); ++id) {
        int64_t at = start + offset(c, id), end = start + offset(c, id + 1);
        bench_idle_until(at);
        timing_t t = {0};
        if (bench_now_us() < end - 6000) {
            if (!tune(c, id) || !pattern(c, id, buf) ||
                !a4_prepare(f, key(c, id), buf, BENCH_BYTES, 0)) return false;
            if (bench_now_us() < end - 4500) {
                sync_packet(c, id, (unsigned)(bench_now_us() - at), packets[0]);
                memcpy(packets[1], packets[0], A4_PACKET);
                if (!send_pair(lanes(c), packets, &t)) return false;
                for (unsigned s = 0; s < slots(c); ++s) {
                    int64_t before = bench_now_us();
                    if (before >= end - 4200) break; // leave receiver time for CRC and retuning
                    for (unsigned l = 0; l < 2; ++l)
                        if ((lanes(c) & (1u << l)) && !a4_emit(f, s, l, packets[l])) return false;
                    if (!send_pair(lanes(c), packets, &t)) return false;
                    unsigned elapsed = (unsigned)(bench_now_us() - before);
                    if (elapsed > t.worst) t.worst = elapsed;
                    t.count++;
                }
            }
        }
        unsigned service = (unsigned)(bench_now_us() - at);
        char line[180];
        snprintf(line, sizeof line, "A4 TX run=%" PRIu32 " id=%u a=%u b=%u service_us=%u slot_max_us=%u skew_max_us=%u",
                 c.run, id, (lanes(c) & 1) ? t.count : 0, (lanes(c) & 2) ? t.count : 0,
                 service, t.worst, t.skew);
        bench_log(line);
    }
    bench_idle_until(start + offset(c, frames(c)));
    return true;
}

typedef struct {
    unsigned id, next, listen_id, misses;
    int64_t deadline;
    uint64_t seen[2];
    bool open, locked;
} tracker_t;

static void collect(bench_config_t c, tracker_t *r, a4_frame_t *f, unsigned l, const uint8_t *p)
{
    if (is_sync(c, p)) {
        unsigned id = get32(p + 8);
        // Ignore duplicates, late headers and anything on the wrong channel.
        if (r->open || id < r->next || mhz(c, id, l) != mhz(c, r->listen_id, l)) return;
        if (!a4_begin(f, key(c, id))) return;
        r->id = id;
        r->next = id + 1;
        r->locked = r->open = true;
        r->misses = 0;
        r->seen[0] = r->seen[1] = 0;
        // Re-anchor on each received header. Account for the sync packet and
        // leave a guard before the next one, without comparing absolute clocks.
        r->deadline = bench_now_us() + offset(c, id + 1) - offset(c, id) - get32(p + 12) - 3200;
        return;
    }
    if (!r->open || (p[16] | ((unsigned)p[17] << 8)) != BENCH_BYTES ||
        p[20] >= 4 || p[21] >= 16 || a4_accept(f, l, p, A4_PACKET) == A4_REJECT) return;
    unsigned slot = p[20] + 4 * (p[21] / (c.mode == 'S' ? 2 : 1));
    r->seen[l] |= UINT64_C(1) << slot;
}

static bool advance(bench_config_t c, tracker_t *r, a4_frame_t *f, uint8_t *buf)
{
    if (r->open) {
        r->open = false;
        bool ok = a4_finish(f, buf, BENCH_BYTES) && pattern(c, r->id, buf);
        char line[160];
        snprintf(line, sizeof line, "A4 RX run=%" PRIu32 " id=%u a=%" PRIx64 " b=%" PRIx64 " ok=%u",
                 c.run, r->id, r->seen[0], r->seen[1], (unsigned)ok);
        bench_log(line);
        r->listen_id = r->next;
    } else if (r->locked) {
        r->listen_id++;
        if (++r->misses >= 3) {
            r->locked = false;
            r->listen_id = 0;
        }
    } else {
        r->listen_id++; // cold search: one full sweep plus one guard period per pair
    }
    r->deadline += offset(c, r->locked ? 1 : 17);
    return !c.hop || tune(c, r->listen_id);
}

static bool receive(bench_config_t c, a4_frame_t *f, uint8_t *buf, int64_t start)
{
    int64_t end = start + (c.seconds + 30) * INT64_C(1000000);
    tracker_t r = {.deadline = start + offset(c, 17)};
    int64_t yield_at = start + 150000;
    uint8_t data[A4_PACKET];
    while (bench_now_us() < end) {
        if (bench_now_us() >= r.deadline) {
            if (!advance(c, &r, f, buf)) return false;
            // One RTOS tick during the inter-frame guard; also yield during a long search.
            bench_idle_until(bench_now_us() + 1200);
            yield_at = bench_now_us() + 150000;
        } else if (!r.locked && bench_now_us() >= yield_at) {
            bench_idle_until(bench_now_us() + 1200);
            yield_at = bench_now_us() + 150000;
        }
        for (unsigned l = 0; l < 2; ++l) {
            if (!(lanes(c) & (1u << l))) continue;
            bool got = false;
            if (!bench_radio_fetch(l, data, &got)) return false;
            if (got) collect(c, &r, f, l, data);
        }
    }
    return true;
}

bool bench_run(bench_config_t c, a4_frame_t *frame, uint8_t *payload)
{
    if (!frame || !payload || !c.run || !c.mode || !strchr("ABMS", c.mode) ||
        (c.seconds != 60 && c.seconds != 900) ||
        a4_slot_count(BENCH_BYTES, key(c, 0).mode) != slots(c)) return false;
    if (!bench_radio_init(lanes(c), !c.tx, mhz(c, 0, 0), mhz(c, 0, 1))) return false;
    const char *role = c.tx ? "TX" : "RX";
    char line[128];
    snprintf(line, sizeof line, "A4 START role=%s run=%" PRIu32 " mode=%c hop=%u seconds=%u",
             role, c.run, c.mode, (unsigned)c.hop, c.seconds);
    bench_log(line);
    int64_t start = bench_now_us();
    bool ok = c.tx ? transmit(c, frame, payload, start) : receive(c, frame, payload, start);
    int64_t elapsed = bench_now_us() - start;
    bench_radio_stop();
    if (ok) {
        snprintf(line, sizeof line, "A4 END role=%s run=%" PRIu32 " elapsed_us=%" PRId64, role, c.run, elapsed);
        bench_log(line);
    }
    return ok;
}
