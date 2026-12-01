#include "wire.h"
#include <string.h>

unsigned part_count(unsigned size) { return (size + CHUNK - 1) / CHUNK; }

bool valid_packet(const video_packet_t *p)
{
    return p->magic == VIDEO_MAGIC && p->version == VIDEO_VERSION &&
           p->jpeg_len >= 4 && p->jpeg_len <= MAX_JPEG && p->part <= part_count(p->jpeg_len);
}

void xor_bytes(uint8_t *dest, const uint8_t *src, size_t size)
{
    for (size_t i = 0; i < size; i++) dest[i] ^= src[i];
}

bool assemble(assembly_t *a, const video_packet_t *p)
{
    if (!valid_packet(p)) return false;
    unsigned count = part_count(p->jpeg_len);
    if (!a->active || a->session != p->session || a->frame_id != p->frame_id) {
        if (a->active && a->session == p->session && (int32_t)(p->frame_id - a->frame_id) <= 0) return false;
        uint8_t *storage = a->jpeg;
        *a = (assembly_t){.jpeg = storage, .active = true, .session = p->session,
                          .frame_id = p->frame_id, .length = p->jpeg_len, .crc32 = p->crc32};
    }
    if (a->complete || a->length != p->jpeg_len || a->crc32 != p->crc32) return false;
    if (p->part == count) {
        if (a->has_parity) return false;
        a->has_parity = true;
        memcpy(a->parity, p->data, CHUNK);
    } else {
        if (a->seen[p->part]) return false;
        unsigned offset = p->part * CHUNK;
        unsigned len = a->length - offset;
        if (len > CHUNK) len = CHUNK;
        memcpy(a->jpeg + offset, p->data, len);
        a->seen[p->part] = 1;
        a->received++;
    }
    if (a->received + 1u == count && a->has_parity) {
        unsigned missing = 0;
        for (unsigned i = 0; i < count; i++) {
            unsigned offset = i * CHUNK;
            unsigned len = a->length - offset;
            if (len > CHUNK) len = CHUNK;
            if (a->seen[i]) xor_bytes(a->parity, a->jpeg + offset, len);
            else missing = i;
        }
        unsigned offset = missing * CHUNK, len = a->length - offset;
        memcpy(a->jpeg + offset, a->parity, len > CHUNK ? CHUNK : len);
        a->received++;
    }
    a->complete = a->received == count;
    return a->complete;
}
