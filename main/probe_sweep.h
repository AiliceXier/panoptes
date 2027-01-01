#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { PROBE_HZ = 15, PROBE_SLOTS = PROBE_HZ * 60, PROBE_SWEEP_STEPS = 4 };

typedef struct {
    uint32_t round;
    unsigned step;
} probe_sweep_t;

static inline int probe_sweep_quality(probe_sweep_t sweep)
{
    static const int quality[PROBE_SWEEP_STEPS] = {22, 26, 30, 34};
    return quality[sweep.step - 1];
}

// Only a completed measurement advances the sweep. Retry the same step on
// sensor errors, keeping the log's one-based (round, step) pair unambiguous.
static inline void probe_sweep_advance(probe_sweep_t *sweep)
{
    if (++sweep->step > PROBE_SWEEP_STEPS) {
        sweep->step = 1;
        sweep->round++;
    }
}

typedef struct {
    unsigned next, after_valid, max_gap;
} probe_slots_t;

static inline int64_t probe_next_us(const probe_slots_t *slots)
{
    return ((int64_t)slots->next * 1000000 + PROBE_HZ - 1) / PROBE_HZ;
}

// Assign each attempt to its start slot. Skip elapsed slots after a stall.
// The terminal slot index is a sentinel: no attempt starts at or after 60 s.
static inline unsigned probe_slot_at(int64_t elapsed_us)
{
    return elapsed_us >= 60000000 ? PROBE_SLOTS : (unsigned)(elapsed_us * PROBE_HZ / 1000000);
}

static inline void probe_slot_finish(probe_slots_t *slots, unsigned slot, bool valid)
{
    slots->next = slot + 1;
    if (valid) {
        unsigned gap = slot - slots->after_valid;
        if (gap > slots->max_gap) slots->max_gap = gap;
        slots->after_valid = slots->next;
    }
}

static inline unsigned probe_max_gap(const probe_slots_t *slots)
{
    unsigned tail = PROBE_SLOTS - slots->after_valid;
    return tail > slots->max_gap ? tail : slots->max_gap;
}
