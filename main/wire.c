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

fragment_result_t assemble_fragment(assembly_t *a, const video_packet_t *p)
{
    if (!valid_packet(p)) return FRAGMENT_IGNORED;
    unsigned count = part_count(p->jpeg_len);
    if (!a->active || a->session != p->session || a->frame_id != p->frame_id) {
        uint32_t previous_session;
        if (!a->active) {
            // All 32-bit session IDs are valid, including zero.
            previous_session = p->session;
        } else if (p->session != a->session) {
            if (p->session == a->previous_session) return FRAGMENT_IGNORED;
            previous_session = a->session;
        } else {
            if (p->frame_id - a->frame_id >= UINT32_C(0x80000000)) return FRAGMENT_IGNORED;
            previous_session = a->previous_session;
        }
        uint8_t *storage = a->jpeg;
        assembly_counts_t counts = a->counts;
        if (a->active && !a->complete) counts.partial_abandoned++;
        *a = (assembly_t){.jpeg = storage, .counts = counts, .active = true, .session = p->session,
                          .previous_session = previous_session,
                          .frame_id = p->frame_id, .length = p->jpeg_len, .crc32 = p->crc32};
    }
    if (a->complete || a->length != p->jpeg_len || a->crc32 != p->crc32) return FRAGMENT_IGNORED;
    if (p->part == count) {
        if (a->has_parity) return FRAGMENT_IGNORED;
        a->has_parity = true;
        memcpy(a->parity, p->data, CHUNK);
    } else {
        if (a->seen[p->part]) return FRAGMENT_IGNORED;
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
        a->counts.xor_repaired++;
    }
    a->complete = a->received == count;
    if (a->complete) a->counts.assembled++;
    return a->complete ? FRAME_READY : FRAGMENT_STORED;
}

bool assemble(assembly_t *a, const video_packet_t *p)
{
    return assemble_fragment(a, p) == FRAME_READY;
}
