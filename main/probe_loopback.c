#include "sdkconfig.h"
#ifdef CONFIG_A3_PROBE_SWEEP

#include "probe_loopback.h"
#include "a4_wire.h"
#include "vga_jpeg.h"
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <string.h>

typedef struct {
    unsigned slots, dropped;
    int64_t encode_us, rx_us;
} loopback_stats_t;

static camera_fb_t *first_vga_frame(void)
{
    for (unsigned attempt = 0; attempt < 3; attempt++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) continue;
        if (fb->format == PIXFORMAT_JPEG && fb->width == VGA_JPEG_WIDTH &&
            fb->height == VGA_JPEG_HEIGHT && fb->len && fb->len <= A4_MAX_BYTES &&
            vga_jpeg_header(fb->buf, fb->len)) return fb;
        esp_camera_fb_return(fb);
    }
    return NULL;
}

// Time only the two codec paths. Capture, PSRAM allocation, loss injection
// and the independent byte comparison are outside these measurements.
static const char *check_frame(const camera_fb_t *fb, a4_frame_t *tx, a4_frame_t *rx,
                               uint8_t *out, loopback_stats_t *stats)
{
    const a4_key_t key = {.session = 1, .frame_id = 1, .epoch = 1, .mode = A4_STRIPE};
    unsigned groups = (fb->len + A4_GROUP_BYTES - 1) / A4_GROUP_BYTES;
    unsigned symbols = (fb->len + A4_FEC_BYTES - 1) / A4_FEC_BYTES + groups * A4_FEC_PARITY;
    stats->slots = a4_slot_count(fb->len, key.mode);
    int64_t start = esp_timer_get_time();
    bool ok = a4_prepare(tx, key, fb->buf, fb->len, 0);
    stats->encode_us = esp_timer_get_time() - start;
    if (!ok) return "prepare";
    start = esp_timer_get_time();
    ok = a4_begin(rx, key);
    stats->rx_us = esp_timer_get_time() - start;
    if (!ok) return "begin";

    uint8_t packet[A4_PACKET], erased[A4_GROUPS] = {0};
    unsigned emitted = 0;
    for (unsigned slot = 0; slot < stats->slots; slot++) {
        for (unsigned lane = 0; lane < 2; lane++) {
            start = esp_timer_get_time();
            ok = a4_emit(tx, slot, lane, packet);
            stats->encode_us += esp_timer_get_time() - start;
            if (!ok) {
                if (lane == 1) continue; // Idle B lane in a short stripe.
                return "emit";
            }
            emitted++;
            unsigned group = packet[20], symbol = packet[21];
            if (group >= groups) return "group";
            // In a one-data-symbol tail these are the data symbol and P.
            if (symbol < 2) {
                if (erased[group] & (1u << symbol)) return "duplicate_drop";
                erased[group] |= 1u << symbol;
                stats->dropped++;
                continue;
            }
            start = esp_timer_get_time();
            a4_result_t result = a4_accept(rx, lane, packet, sizeof(packet));
            stats->rx_us += esp_timer_get_time() - start;
            if (result != A4_STORED) return "accept";
        }
    }
    if (emitted != symbols || stats->dropped != 2 * groups) return "symbol_count";
    start = esp_timer_get_time();
    ok = a4_finish(rx, out, fb->len);
    stats->rx_us += esp_timer_get_time() - start;
    if (!ok) return "finish";
    if (rx->length != fb->len || memcmp(out, fb->buf, fb->len)) return "byte_mismatch";
    return NULL;
}

void probe_loopback(void)
{
    loopback_stats_t stats = {0};
    camera_fb_t *fb = first_vga_frame();
    unsigned bytes = fb ? (unsigned)fb->len : 0;
    const char *status = "SKIP", *reason = "no_valid_vga_in_3_attempts";
    if (fb) {
        const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        a4_frame_t *tx = heap_caps_malloc(sizeof(*tx), caps);
        a4_frame_t *rx = tx ? heap_caps_malloc(sizeof(*rx), caps) : NULL;
        uint8_t *out = rx ? heap_caps_malloc(bytes, caps) : NULL;
        reason = "insufficient_psram";
        if (out) {
            reason = check_frame(fb, tx, rx, out, &stats);
            status = reason ? "FAIL" : "PASS";
            heap_caps_free(out);
        }
        if (rx) heap_caps_free(rx);
        if (tx) heap_caps_free(tx);
        esp_camera_fb_return(fb);
    }
    ESP_LOGI("camera", "LOOPBACK %s no RF jpeg_bytes=%u slots=%u dropped=%u encode_us=%" PRId64
             " rx_us=%" PRId64 " reason=%s", status, bytes, stats.slots, stats.dropped,
             stats.encode_us, stats.rx_us, reason ? reason : "byte_match");
}
#endif
