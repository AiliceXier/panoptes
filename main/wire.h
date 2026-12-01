#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CHUNK = 228, MAX_JPEG = 32768, MAX_PARTS = (MAX_JPEG + CHUNK - 1) / CHUNK,
       VIDEO_MAGIC = 0x5633, VIDEO_VERSION = 1 };

// Both ESP32-S3s use little endian. Fixed-length GFSK payload, including padding.
typedef struct {
    uint32_t session, frame_id, crc32;
    uint16_t jpeg_len, battery_mv, magic;
    uint8_t part, version;
    uint8_t data[CHUNK];
} video_packet_t;
_Static_assert(sizeof(video_packet_t) == 248 && offsetof(video_packet_t, data) == 20, "wire layout");

typedef struct {
    uint32_t assembled, xor_repaired, partial_abandoned;
} assembly_counts_t;

typedef struct {
    uint8_t *jpeg;
    assembly_counts_t counts;
    uint32_t session, previous_session, frame_id, crc32;
    uint16_t length;
    uint8_t received, seen[MAX_PARTS], parity[CHUNK];
    bool active, complete, has_parity;
} assembly_t;

unsigned part_count(unsigned size);
bool valid_packet(const video_packet_t *p);

// Only stored fragments and newly completed frames advance the hop schedule.
typedef enum {
    FRAGMENT_IGNORED,
    FRAGMENT_STORED,
    FRAME_READY,
} fragment_result_t;
fragment_result_t assemble_fragment(assembly_t *a, const video_packet_t *p);
bool assemble(assembly_t *a, const video_packet_t *p);
void xor_bytes(uint8_t *dest, const uint8_t *src, size_t size);
