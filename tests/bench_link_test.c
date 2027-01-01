// Run the real scheduler twice on a virtual clock. The only transport between
// the two sides is a capture of the packets, frequencies and delivery times.
#include "bench_link.h"
#include "bench_radio.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum { MAX_PACKETS = 900 * 33, START_DELAY_US = 2000000, AIR_US = 1100 };
typedef struct {
    int64_t done;
    unsigned mhz;
    uint8_t bytes[A4_PACKET];
} event_t;

static event_t air[2][MAX_PACKETS];
static unsigned count[2], cursor[2], channel[2], enabled, pending, launched;
static int64_t now, listening[2];
static bench_config_t config;
static a4_frame_t workspace;
static uint8_t payload[BENCH_BYTES];
static FILE *output;
static bool inject, fail_poll, stopped, started, ended;
static unsigned rows, good, last;

int64_t bench_now_us(void)
{
    return now;
}

void bench_idle_until(int64_t deadline_us)
{
    if (deadline_us > now) now = deadline_us;
}

static unsigned lanes(void)
{
    return config.mode == 'A' ? 1 : config.mode == 'B' ? 2 : 3;
}

static unsigned slots(void)
{
    return config.mode == 'S' ? 32 : 64;
}

bool bench_radio_init(unsigned mask, bool listen, unsigned a_mhz, unsigned b_mhz)
{
    assert(!enabled && mask == lanes() && listen != config.tx);
    enabled = mask;
    channel[0] = a_mhz;
    channel[1] = b_mhz;
    listening[0] = listening[1] = now;
    return true;
}

bool bench_radio_tune(unsigned lane, unsigned mhz, bool listen)
{
    assert(lane < 2 && (enabled & (1u << lane)) && listen != config.tx && !pending);
    now += 50;
    channel[lane] = mhz;
    listening[lane] = now;
    return true;
}

bool bench_radio_launch(unsigned lane, const uint8_t *data)
{
    assert(config.tx && lane < 2 && (enabled & (1u << lane)) && !(launched & (1u << lane)));
    assert(count[lane] < MAX_PACKETS);
    unsigned id = count[lane] / (slots() + 1);
    unsigned hop = (config.hop ? 7 * id : 0) + 8 * lane;
    assert(channel[lane] == 2405 + (hop % 16) * 5);
    event_t *event = &air[lane][count[lane]++];
    now += 300; // SPI work up to SetTx. The other lane may already be in flight.
    event->done = now + AIR_US;
    event->mhz = channel[lane];
    memcpy(event->bytes, data, A4_PACKET);
    launched |= 1u << lane;
    pending |= 1u << lane;
    return true;
}

bool bench_radio_poll(unsigned lane, bool *done)
{
    // A blocking send on the first lane fails here even if RX later got every byte.
    assert(config.tx && launched == enabled && lane < 2 && (pending & (1u << lane)));
    if (fail_poll) return false;
    now += 10;
    *done = now >= air[lane][count[lane]-1].done;
    if (*done) pending &= ~(1u << lane);
    if (!pending) launched = 0;
    return true;
}

bool bench_radio_fetch(unsigned lane, uint8_t *data, bool *received)
{
    assert(!config.tx && lane < 2 && (enabled & (1u << lane)));
    now += 100;
    *received = false;
    while (cursor[lane] < count[lane]) {
        unsigned index = cursor[lane];
        const event_t *event = &air[lane][index];
        if (event->done > now) break;
        ++cursor[lane];
        if (event->mhz != channel[lane] || event->done - AIR_US < listening[lane]) continue;
        unsigned id = index / (slots()+1), position = index % (slots()+1);
        if (inject) {
            if (id == 11 && !position && !lane) continue; // only B hears sync
            if (id == 12 && position && position <= 4) continue; // 2 lost per group
            if (id == 13 && position && position <= 5) continue; // beyond FEC
            if (id == 23 && !position) continue; // lose both sync copies
        }
        memcpy(data, event->bytes, A4_PACKET);
        *received = true;
    }
    if (*received) now += 260;
    return true;
}

void bench_radio_stop(void)
{
    assert(enabled && !stopped && (!pending || fail_poll));
    enabled = pending = launched = 0;
    stopped = true;
}

void bench_log(const char *line)
{
    if (output) fprintf(output, "%s\n", line);
    assert(!ended);
    if (!strncmp(line, "A4 START ", 9)) {
        assert(!started);
        started = true;
        return;
    }
    assert(started);
    if (!strncmp(line, "A4 END ", 7)) {
        ended = true;
        return;
    }
    unsigned id, got_a, got_b, ok, service, maximum, skew;
    if (config.tx) {
        assert(sscanf(line, "A4 TX run=1234 id=%u a=%u b=%u service_us=%u slot_max_us=%u skew_max_us=%u",
                      &id, &got_a, &got_b, &service, &maximum, &skew) == 6);
        assert(id == rows && got_a == ((lanes() & 1) ? slots() : 0) && got_b == ((lanes() & 2) ? slots() : 0));
        assert(service >= maximum && maximum >= AIR_US + 300 && skew == (lanes() == 3 ? 300u : 0u));
    } else {
        uint64_t a, b;
        assert(sscanf(line, "A4 RX run=1234 id=%u a=%" SCNx64 " b=%" SCNx64 " ok=%u",
                      &id, &a, &b, &ok) == 4);
        assert(!rows || id > last);
        assert(!inject || id != 23);
        assert(ok == !(inject && id == 13));
        uint64_t expected = config.mode == 'S' ? UINT32_MAX : UINT64_MAX;
        if (inject && id == 12) expected &= ~UINT64_C(15);
        if (inject && id == 13) expected &= ~UINT64_C(31);
        assert(a == ((lanes() & 1) ? expected : 0) && b == ((lanes() & 2) ? expected : 0));
        good += ok;
    }
    last = id;
    ++rows;
}

static void run_side(bool tx, const char *path)
{
    config.tx = tx;
    now = tx ? START_DELAY_US : 0;
    stopped = started = ended = false;
    rows = good = last = 0;
    cursor[0] = cursor[1] = 0;
    if (tx) count[0] = count[1] = 0;
    memset(&workspace, 0, sizeof(workspace));
    memset(payload, 0, sizeof(payload));
    output = path ? fopen(path, "wx") : NULL;
    assert(!path || output);
    bool result = bench_run(config, &workspace, payload);
    if (output) assert(fclose(output) == 0);
    assert(stopped && result == !fail_poll && ended == result);
    if (fail_poll) return;
    unsigned n = config.mode == 'S' ? 900 : 450;
    if (tx) {
        assert(rows == n && now >= START_DELAY_US + 60000000);
        for (unsigned lane = 0; lane < 2; lane++)
            assert(count[lane] == ((lanes() & (1u << lane)) ? n * (slots() + 1) : 0));
    } else {
        assert(now >= 90000000 && last == n-1);
        // The two-second lead spans one 17-period search dwell at 15 Hz.
        // RX first tunes to id 1 in that case, and id 0 at 7.5 Hz.
        unsigned acquired = n - (config.hop && config.mode == 'S');
        assert(rows == acquired - (inject ? 1u : 0u) && good == acquired - (inject ? 2u : 0u));
    }
}

int main(int argc, char **argv)
{
    assert(argc == 1 || argc == 3);
    config = (bench_config_t){.run = 1234, .seconds = 60, .mode = 'S', .hop = true};
    run_side(true, argc == 3 ? argv[1] : NULL);
    run_side(false, argc == 3 ? argv[2] : NULL);
    inject = true;
    run_side(false, NULL);
    inject = false;
    for (const char *m = "ABM"; *m; ++m) {
        config.mode = *m;
        config.hop = *m != 'A';
        run_side(true, NULL);
        run_side(false, NULL);
    }
    fail_poll = true;
    run_side(true, NULL);
    puts("A4 bench virtual clock: A/B/M/S, FHSS loss, FEC limits and poll fault passed (no RF)");
}
