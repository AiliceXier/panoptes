#include "../main/vga_jpeg.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Synthetic baseline markers. The probe checks header dimensions and framing,
// not whether the compressed scan can be decoded.
static const uint8_t frame[] = {
    0xff, 0xd8,
    0xff, 0xe0, 0, 4, 0x41, 0x42,
    0xff, 0xc0, 0, 17, 8, 1, 224, 2, 128, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1,
    0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0,
    0x17, 0x98, 0xff, 0xd9
};

static void reject_change(size_t offset, uint8_t value)
{
    uint8_t changed[sizeof(frame)];
    memcpy(changed, frame, sizeof(frame));
    changed[offset] = value;
    assert(!vga_jpeg_header(changed, sizeof(changed)));
}

int main(void)
{
    assert(vga_jpeg_header(frame, sizeof(frame)));
    assert(!vga_jpeg_header(NULL, sizeof(frame)));
    for (size_t i = 0; i < sizeof(frame); i++) {
        assert(!vga_jpeg_header(frame, i));
        // An EOI alone cannot repair a partial segment or a missing scan.
        if (i <= sizeof(frame) - 4) {
            uint8_t truncated[sizeof(frame)];
            memcpy(truncated, frame, i);
            truncated[i] = 0xff;
            truncated[i + 1] = 0xd9;
            assert(!vga_jpeg_header(truncated, i + 2));
        }
    }
    reject_change(1, 0);                  // Missing SOI
    reject_change(sizeof(frame) - 1, 0); // Missing EOI
    reject_change(4, 0xff);               // APP length extends beyond frame
    reject_change(5, 1);                  // APP length shorter than length field
    reject_change(5, 23);                 // SOF0 bytes entirely inside APP data
    reject_change(9, 0xc2);               // Progressive SOF
    reject_change(11, 10);                // Short SOF0
    reject_change(14, 223);               // Wrong height
    reject_change(16, 127);               // Wrong width
    reject_change(17, 4);                 // SOF0 component count mismatch
    reject_change(28, 0xe1);              // Missing SOS
    reject_change(30, 7);                 // Short SOS
    reject_change(31, 4);                 // SOS component count mismatch
    puts("VGA JPEG marker checks passed");
}
