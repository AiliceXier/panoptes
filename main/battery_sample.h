#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { BATTERY_PERIOD_MS = 1000, BATTERY_MAX_AGE_US = 2 * BATTERY_PERIOD_MS * 1000 };

typedef struct {
    int64_t started_us;
    uint16_t mv;
} battery_sample_t;

static inline bool battery_valid_mv(uint16_t mv)
{
    return mv >= 2500 && mv <= 4300;
}

static inline uint16_t battery_bus_mv(const uint8_t raw[2])
{
    // INA219 VBUS occupies bits 15..3 with a 4 mV LSB. The low bits are status.
    uint16_t mv = ((((unsigned)raw[0] << 8) | raw[1]) >> 3) * 4;
    return battery_valid_mv(mv) ? mv : 0;
}

static inline uint16_t battery_sample_mv(battery_sample_t sample, int64_t now_us)
{
    return now_us >= sample.started_us && now_us - sample.started_us < BATTERY_MAX_AGE_US
           ? sample.mv : 0;
}
