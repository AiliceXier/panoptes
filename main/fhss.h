#pragma once
#include "wire.h"

enum { FHSS_CHANNEL_COUNT = 16, FHSS_SEARCH_DWELL_US = 2000000 };

static inline unsigned fhss_mhz(uint32_t frame_id)
{
    return 2405 + 5 * ((frame_id * 7u) % FHSS_CHANNEL_COUNT);
}

typedef struct {
    uint32_t frame_id, session;
    int64_t frame_start_us, period_us;
    unsigned suspect_mhz, rendezvous_slot;
    int64_t rendezvous_deadline_us;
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
    } else if (p->frame_id != rx->frame_id) {
        uint32_t frames = p->frame_id - rx->frame_id;
        int64_t interval = (now - rx->frame_start_us) / frames;
        if (interval > 0 && interval < 300000) {
            rx->period_us = (3 * rx->period_us + interval) / 4;
        }
        rx->frame_start_us = now;
    }
    rx->session = p->session;
    rx->frame_id = p->frame_id;
    rx->rendezvous_deadline_us = 0;
    if (mhz == rx->suspect_mhz) rx->suspect_mhz = 0;
    rx->waiting_tail = !completed && p->part != part_count(p->jpeg_len);
    return rx->waiting_tail ? mhz : fhss_mhz(p->frame_id + 1);
}

static inline unsigned fhss_on_silence(fhss_rx_t *rx, unsigned mhz, int64_t now,
                                       int64_t since_progress)
{
    unsigned expected = fhss_mhz(rx->frame_id + 1);
    if (since_progress > 300000) {
        rx->waiting_tail = false;
        if (!rx->rendezvous_deadline_us) {
            if (rx->period_us) rx->suspect_mhz = expected;
            rx->rendezvous_deadline_us = now + FHSS_SEARCH_DWELL_US;
        } else if (now >= rx->rendezvous_deadline_us) {
            // A 16-channel sweep at the 10 fps target takes 1.6 s. Try another
            // rendezvous slot if no useful fragment arrives during this dwell.
            rx->rendezvous_slot = (rx->rendezvous_slot + 1) % FHSS_CHANNEL_COUNT;
            rx->rendezvous_deadline_us = now + FHSS_SEARCH_DWELL_US;
        }
        return fhss_mhz(rx->rendezvous_slot);
    }
    if (rx->waiting_tail && since_progress > 9000) {
        rx->waiting_tail = false;
        return expected;
    }
    // Give a previously missed channel its own burst again. If it is still
    // silent, listen for the following frame before falling back to rendezvous.
    if (mhz == rx->suspect_mhz && mhz == expected &&
        now - rx->frame_start_us >= 3 * rx->period_us / 2 &&
        since_progress >= rx->period_us / 2) {
        return fhss_mhz(rx->frame_id + 2);
    }
    return mhz;
}
