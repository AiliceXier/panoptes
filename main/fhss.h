#pragma once
#include "wire.h"

enum { FHSS_CHANNEL_COUNT = 16, FHSS_SEARCH_DWELL_US = 2000000,
       FHSS_STABLE_INTERVALS = 3 };

static inline unsigned fhss_mhz(uint32_t frame_id)
{
    return 2405 + 5 * ((frame_id * 7u) % FHSS_CHANNEL_COUNT);
}

typedef struct {
    uint32_t frame_id, session;
    int64_t frame_start_us, period_us, listen_start_us, rendezvous_deadline_us;
    uint16_t suspect_slots;
    uint8_t expected_offset, rendezvous_slot, stable_intervals;
    bool waiting_tail;
} fhss_rx_t;

// Caller passes only fragments that advanced assembly on their expected frequency.
static inline unsigned fhss_on_fragment(fhss_rx_t *rx, const video_packet_t *p,
                                        bool completed, int64_t now)
{
    unsigned mhz = fhss_mhz(p->frame_id);
    if (!rx->period_us || rx->session != p->session) {
        rx->period_us = 100000;
        rx->frame_start_us = now;
        rx->suspect_slots = 0;
        rx->stable_intervals = 0;
    } else if (p->frame_id != rx->frame_id) {
        uint32_t frames = p->frame_id - rx->frame_id;
        int64_t interval = (now - rx->frame_start_us) / frames;
        // Predict a first miss only at the normal 10-15 fps cadence. Require
        // consecutive first packets close to the estimate, not tail fragments
        // or an average across a gap in reception.
        int64_t tolerance = rx->period_us / 16;
        if (frames == 1 && p->part == 0 && interval >= 60000 && interval <= 110000 &&
            interval >= rx->period_us - tolerance && interval <= rx->period_us + tolerance) {
            if (rx->stable_intervals < FHSS_STABLE_INTERVALS) rx->stable_intervals++;
        } else {
            rx->stable_intervals = 0;
        }
        if (interval > 0 && interval < 300000) {
            rx->period_us = (3 * rx->period_us + interval) / 4;
        }
        rx->frame_start_us = now;
    }
    rx->session = p->session;
    rx->frame_id = p->frame_id;
    rx->expected_offset = 1;
    rx->listen_start_us = now;
    rx->rendezvous_deadline_us = 0;
    rx->suspect_slots &= ~(1u << (p->frame_id % FHSS_CHANNEL_COUNT));
    rx->waiting_tail = !completed && p->part != part_count(p->jpeg_len);
    return rx->waiting_tail ? mhz : fhss_mhz(p->frame_id + 1);
}

static inline unsigned fhss_on_silence(fhss_rx_t *rx, unsigned mhz, int64_t now,
                                       int64_t since_progress)
{
    uint32_t expected_id = rx->frame_id + rx->expected_offset;
    unsigned expected = fhss_mhz(expected_id);
    uint16_t slot_bit = (uint16_t)(1u << (expected_id % FHSS_CHANNEL_COUNT));
    // After two observed misses the third burst can start just after 300 ms
    // at 10 fps. Grant it up to one more 100 ms slot before a long search.
    int64_t timeout_us = rx->expected_offset == 3 ? 400000 : 300000;
    if (since_progress > timeout_us) {
        if (!rx->rendezvous_deadline_us) {
            if (rx->period_us && !rx->waiting_tail && mhz == expected &&
                now - rx->listen_start_us >= rx->period_us / 2) {
                rx->suspect_slots |= slot_bit;
            }
            rx->rendezvous_deadline_us = now + FHSS_SEARCH_DWELL_US;
        } else if (now >= rx->rendezvous_deadline_us) {
            // A 16-channel sweep at the 10 fps target takes 1.6 s. Try another
            // anchor separated in both hop order and MHz. Step 3 visits all 16.
            rx->rendezvous_slot = (rx->rendezvous_slot + 3) % FHSS_CHANNEL_COUNT;
            rx->rendezvous_deadline_us = now + FHSS_SEARCH_DWELL_US;
        }
        rx->waiting_tail = false;
        return fhss_mhz(rx->rendezvous_slot);
    }
    if (rx->waiting_tail && since_progress > 9000) {
        rx->waiting_tail = false;
        rx->listen_start_us = now;
        return expected;
    }
    // Wait half a period past the expected start on a known suspect channel.
    // With a steady cadence, also probe past a first miss, but grant a late
    // camera burst another quarter-period. Neither case can skip >2 channels.
    bool suspect = (rx->suspect_slots & slot_bit) != 0;
    int64_t probe_after = (4 * rx->expected_offset + (suspect ? 2 : 3)) * rx->period_us / 4;
    if (rx->expected_offset < 3 && (suspect || rx->stable_intervals == FHSS_STABLE_INTERVALS) &&
        mhz == expected && now - rx->frame_start_us >= probe_after &&
        now - rx->listen_start_us >= rx->period_us / 2) {
        rx->expected_offset++;
        rx->listen_start_us = now;
        return fhss_mhz(rx->frame_id + rx->expected_offset);
    }
    return mhz;
}
