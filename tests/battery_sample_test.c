#include <assert.h>
#include "../main/battery_sample.h"

int main(void)
{
    battery_sample_t sample = {0};
    assert(battery_sample_mv(sample, 0) == 0);
    for (unsigned code = 0; code <= UINT16_MAX; code++) {
        uint8_t raw[2] = {code >> 8, code & 0xff};
        unsigned expected = (code / 8) * 4;
        if (expected < 2500 || expected > 4300) expected = 0;
        assert(battery_bus_mv(raw) == expected);
    }

    // Check freshness past the 32-bit microsecond wrap and across a stalled read.
    int64_t start = INT64_C(4294967290);
    sample = (battery_sample_t){.started_us = start, .mv = 3800};
    assert(battery_sample_mv(sample, start - 1) == 0);
    assert(battery_sample_mv(sample, start) == 3800);
    assert(battery_sample_mv(sample, start + 1999999) == 3800);
    assert(battery_sample_mv(sample, start + 2000000) == 0);
    sample = (battery_sample_t){.started_us = start + 3000000};
    assert(battery_sample_mv(sample, start + 3000000) == 0);
    sample = (battery_sample_t){.started_us = start + 4000000, .mv = 3720};
    assert(battery_sample_mv(sample, start + 4000100) == 3720);
    return 0;
}
