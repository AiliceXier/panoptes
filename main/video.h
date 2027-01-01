#pragma once
#include "sdkconfig.h"
#include "wire.h"

enum { VIDEO_W = 320, VIDEO_H = 240 };
void battery_init(void);
uint16_t battery_read_mv(void);
int battery_percent(uint16_t mv);

void radio_bus_init(void);
void radio_init(bool listen);
void radio_recover(bool listen);
unsigned radio_channel(uint32_t frame_id);
// Runtime calls return false on a device fault. An empty RX poll succeeds
// with *received=false and never requests reconfiguration.
bool radio_tune(unsigned mhz);
bool radio_listen(void);
bool radio_listening(void);
bool radio_send(const video_packet_t *p);
bool radio_read(video_packet_t *p, bool *received);
bool radio_packet_rssi(int *rssi);

void camera_run(void);
void receiver_run(void);

typedef struct {
    uint8_t *jpeg;
    uint16_t length, tx_mv;
    uint32_t id, crc32;
    int rssi;
    unsigned mhz;
    int64_t first_fragment_us, assembled_us;
} picture_t;
void display_init(void);
bool display_decode(const picture_t *picture);
typedef enum { SCREEN_WAIT_RADIO, SCREEN_WAIT_VIDEO, SCREEN_LIVE } screen_state_t;
void display_paint(screen_state_t state, unsigned fps10, uint16_t tx_mv, uint16_t rx_mv, int rssi, unsigned mhz,
                   uint32_t screen_frame);
