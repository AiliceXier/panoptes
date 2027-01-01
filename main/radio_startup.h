#pragma once
#include <stdbool.h>
#include "sx128x.h"
#include "wire.h"

sx128x_status_t radio_set_channel(const void *dev, unsigned mhz);
sx128x_status_t radio_get_irq(const void *dev, sx128x_irq_mask_t *irq);
sx128x_status_t radio_check_rx(const void *dev);
// Idle, CRC errors and unexpected packet sizes are normal RX outcomes.
sx128x_status_t radio_fetch_packet(const void *dev, video_packet_t *p, bool *received);
// NULL on success; otherwise the failing startup step. Each call resets the chip.
const char *radio_start_chip(const void *dev, unsigned mhz, bool listen, uint8_t version[2],
                             void (*delay_ms)(unsigned));
