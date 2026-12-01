#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/wire.h"

static uint8_t source[MAX_JPEG], output[MAX_JPEG + 1];
static video_packet_t packets[MAX_PARTS + 1];

static unsigned split(unsigned length, uint32_t id)
{
    unsigned count = part_count(length);
    video_packet_t base = {.magic = VIDEO_MAGIC, .version = VIDEO_VERSION, .session = 123,
                           .frame_id = id, .crc32 = 0x12345678, .jpeg_len = length};
    packets[count] = base;
    packets[count].part = count;
    for (unsigned i = 0; i < count; i++) {
        packets[i] = base;
        packets[i].part = i;
        unsigned size = length-i*CHUNK;
        if (size > CHUNK) size = CHUNK;
        memcpy(packets[i].data, source+i*CHUNK, size);
        xor_bytes(packets[count].data, packets[i].data, CHUNK);
    }
    return count;
}

static void check_size(unsigned size)
{
    unsigned n = split(size, 11);
    for (unsigned lost = 0; lost <= n; lost++) {
        memset(output, 0xa5, sizeof(output));
        assembly_t frame = {.jpeg = output};
        unsigned completed = 0;
        for (int i = (int)n; i >= 0; i--) {
            if ((unsigned)i == lost) continue;
            completed += assemble(&frame, &packets[i]);
            completed += assemble(&frame, &packets[i]);
        }
        assert(completed == 1 && memcmp(source, output, size) == 0 && output[size] == 0xa5);
    }
}

static void check_fragment_progress(void)
{
    unsigned count = split(3 * CHUNK, 32);
    assembly_t frame = {.jpeg = output};
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_IGNORED);

    // An older burst uses this same frequency every 16 frames.
    video_packet_t tail = packets[count];
    tail.frame_id -= 16;
    assert(assemble_fragment(&frame, &tail) == FRAGMENT_IGNORED);
    tail = packets[count];
    tail.crc32++;
    assert(assemble_fragment(&frame, &tail) == FRAGMENT_IGNORED);
    assert(frame.received == 1 && !frame.has_parity);

    assert(assemble_fragment(&frame, &packets[count]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &packets[count]) == FRAGMENT_IGNORED);
    assert(assemble_fragment(&frame, &packets[1]) == FRAME_READY);
    assert(assemble_fragment(&frame, &packets[2]) == FRAGMENT_IGNORED);
    assert(memcmp(source, output, frame.length) == 0);
}

static void check_delayed_previous_session(void)
{
    assembly_t frame = {.jpeg = output};
    unsigned count = split(CHUNK, 16);
    video_packet_t old_tail = packets[count];
    old_tail.session = 0;
    assert(assemble_fragment(&frame, &old_tail) == FRAME_READY);

    // Frame 0 after restart is on the same channel as frame 16 before restart.
    split(2 * CHUNK, 0);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &old_tail) == FRAGMENT_IGNORED);
    assert(assemble_fragment(&frame, &packets[1]) == FRAME_READY);
    assert(memcmp(source, output, 2 * CHUNK) == 0);

    // Remember the retired session on later frames, then accept a third boot.
    split(2 * CHUNK, 16);
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(assemble_fragment(&frame, &old_tail) == FRAGMENT_IGNORED);
    packets[0].session = 456;
    packets[0].frame_id = 0;
    assert(assemble_fragment(&frame, &packets[0]) == FRAGMENT_STORED);
    assert(frame.session == 456 && frame.frame_id == 0);
}

int main(void)
{
    for (unsigned i = 0; i < sizeof(source); i++) source[i] = (uint8_t)(17*i + i/251);
    unsigned lengths[] = {4, CHUNK-1, CHUNK, CHUNK+1, 5000, MAX_JPEG};
    for (unsigned i = 0; i < sizeof(lengths)/sizeof(*lengths); i++) check_size(lengths[i]);
    check_fragment_progress();
    check_delayed_previous_session();
    assembly_t frame = {.jpeg = output};
    unsigned n = split(900, UINT32_MAX);
    for (unsigned i = 2; i <= n; i++) assert(!assemble(&frame, &packets[i]));
    assert(!frame.complete);
    n = split(440, 0);
    for (unsigned i = 0; i < n; i++) assemble(&frame, &packets[i]);
    assert(frame.complete && memcmp(output, source, 440) == 0);
    packets[0].frame_id = UINT32_MAX;
    assert(!assemble(&frame,&packets[0]) && frame.frame_id == 0);
    packets[0].session++;
    assert(!assemble(&frame,&packets[0]) && frame.frame_id == UINT32_MAX);
    packets[0].jpeg_len = UINT16_MAX;
    assert(!valid_packet(&packets[0]));
    puts("PASS: fragment lengths, duplicates, reordering, parity, two losses, restart, stale tails and wrap");
}
