#pragma once
#include <stdbool.h>
#include "sx128x.h"

sx128x_status_t radio_set_channel(const void *dev, unsigned mhz);
// NULL on success; otherwise the failing startup step. Each call resets the chip.
const char *radio_start_chip(const void *dev, unsigned mhz, bool listen, uint8_t version[2],
                             void (*delay_ms)(unsigned));
