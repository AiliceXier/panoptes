#include "../main/probe_sweep.h"
#include <assert.h>
#include <stdio.h>

static void test_quality_order(void)
{
    static const int expected[] = {22, 26, 30, 34};
    probe_sweep_t sweep = {.round = 1, .step = 1};
    for (unsigned i = 0; i < 12; i++) {
        assert(sweep.round == i / 4 + 1 && sweep.step == i % 4 + 1);
        int requested = probe_sweep_quality(sweep);
        assert(requested == expected[i % 4]);
        // A failed preparation does not consume the step.
        assert(probe_sweep_quality(sweep) == requested);
        probe_sweep_advance(&sweep);
    }
    assert(sweep.round == 4 && sweep.step == 1);
}

static void test_slot_boundaries(void)
{
    probe_slots_t slots = {0};
    assert(PROBE_SLOTS == 900 && probe_next_us(&slots) == 0);
    for (unsigned i = 0; i < PROBE_SLOTS; i++) {
        int64_t due = probe_next_us(&slots);
        if (i) assert(probe_slot_at(due - 1) == i - 1);
        assert(probe_slot_at(due) == i);
        probe_slot_finish(&slots, i, true);
    }
    assert(probe_next_us(&slots) == 60000000 && probe_max_gap(&slots) == 0);
    assert(probe_slot_at(59999999) == 899);
    assert(probe_slot_at(60000000) == PROBE_SLOTS);
    assert(probe_slot_at(64200000) == PROBE_SLOTS);
}

static void test_gaps(void)
{
    probe_slots_t empty = {0};
    assert(probe_max_gap(&empty) == 900);
    for (unsigned i = 0; i < PROBE_SLOTS; i++) probe_slot_finish(&empty, i, false);
    assert(probe_max_gap(&empty) == 900);

    probe_slots_t leading = {0};
    probe_slot_finish(&leading, 2, false);
    for (unsigned i = 5; i < PROBE_SLOTS; i++) probe_slot_finish(&leading, i, true);
    assert(probe_max_gap(&leading) == 5);

    probe_slots_t trailing = {0};
    for (unsigned i = 0; i <= 893; i++) probe_slot_finish(&trailing, i, true);
    probe_slot_finish(&trailing, 895, false);
    assert(probe_max_gap(&trailing) == 6);

    // One valid attempt at 0, then a 400 ms stall and two failed attempts.
    // Slots 1..5 and 7 are missed; 6 and 8 fail. Slot 9 is valid again.
    probe_slots_t blocked = {0};
    probe_slot_finish(&blocked, 0, true);
    unsigned current = probe_slot_at(400000);
    assert(current == 6 && current > blocked.next);
    probe_slot_finish(&blocked, current, false);
    assert(blocked.next == 7);
    probe_slot_finish(&blocked, 8, false);
    for (unsigned i = 9; i < PROBE_SLOTS; i++) probe_slot_finish(&blocked, i, true);
    assert(probe_max_gap(&blocked) == 8);
}

int main(void)
{
    test_quality_order();
    test_slot_boundaries();
    test_gaps();
    puts("Probe sweep and 900-slot gap tests passed");
}
