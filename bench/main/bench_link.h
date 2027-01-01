#pragma once
#include "a4_wire.h"

enum { BENCH_BYTES = 12500 };
typedef struct {
    uint32_t run;
    unsigned seconds;
    char mode; // A, B, M (mirror), S (stripe)
    bool hop, tx;
} bench_config_t;

// One frame workspace and BENCH_BYTES of independent payload, owned by caller.
bool bench_run(bench_config_t cfg, a4_frame_t *frame, uint8_t *payload);
int64_t bench_now_us(void);
void bench_idle_until(int64_t deadline_us);
void bench_log(const char *line);
