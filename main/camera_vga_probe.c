#include "sdkconfig.h"
#ifdef CONFIG_A3_VGA_PROBE

#include "camera_vga_probe.h"
#include "camera_scene.h"
#include "probe_sweep.h"
#ifdef CONFIG_A3_PROBE_SWEEP
#include "probe_loopback.h"
#include "esp_random.h"
#endif
#include "vga_jpeg.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

_Static_assert((int64_t)SCENE_DURATION_US * PROBE_HZ == (int64_t)PROBE_SLOTS * 1000000,
               "VGA probe slot count must cover one scene");
_Static_assert((int)PROBE_SLOTS <= (int)SCENE_CAPACITY, "VGA samples must fit in the scene buffer");

static bool vga_frame(const camera_fb_t *fb)
{
    return fb && fb->format == PIXFORMAT_JPEG && fb->width == VGA_JPEG_WIDTH &&
           fb->height == VGA_JPEG_HEIGHT && vga_jpeg_header(fb->buf, fb->len);
}

#ifdef CONFIG_A3_PROBE_SWEEP
static bool prepare_quality(int quality, size_t buffers)
{
    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor || !sensor->set_quality || sensor->set_quality(sensor, quality) != 0 ||
        sensor->status.quality != quality) return false;
    // Let the sensor settle before draining all queued frames and one that
    // could have been in flight when the JPEG quality changed.
    vTaskDelay(pdMS_TO_TICKS(1000));
    for (size_t i = 0; i <= buffers; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) return false;
        esp_camera_fb_return(fb);
    }
    return true;
}
#endif

static int64_t sample_window(camera_scene_t *scene, unsigned *max_gap)
{
    int64_t start = esp_timer_get_time();
    probe_slots_t slots = {0};
    for (;;) {
        int64_t elapsed = esp_timer_get_time() - start;
        unsigned slot = probe_slot_at(elapsed);
        if (slot == PROBE_SLOTS) {
            *max_gap = probe_max_gap(&slots);
            return elapsed;
        }
        if (slot < slots.next) {
            TickType_t ticks = pdMS_TO_TICKS((probe_next_us(&slots) - elapsed + 999) / 1000);
            vTaskDelay(ticks ? ticks : 1);
            continue;
        }
        camera_fb_t *fb = esp_camera_fb_get();
        // Never attribute a late frame from outside the window to this scene.
        bool valid = esp_timer_get_time() - start < SCENE_DURATION_US && vga_frame(fb);
        probe_slot_finish(&slots, slot, valid);
        camera_scene_add(scene, valid ? (uint32_t)fb->len : 0);
        if (fb) esp_camera_fb_return(fb);
    }
}

void camera_vga_probe(const camera_config_t *base)
{
    camera_config_t config = *base;
    config.frame_size = FRAMESIZE_VGA;
#ifdef CONFIG_A3_PROBE_SWEEP
    probe_sweep_t sweep = {.round = 1, .step = 1};
    const char *setting = "Initial";
    config.jpeg_quality = probe_sweep_quality(sweep);
    ESP_LOGI("camera", "VGA-PROBE sweep Q22/26/30/34, 60 s per setting");
#else
    const char *setting = "Fixed";
    config.jpeg_quality = CONFIG_A3_PROBE_QUALITY;
#endif
    config.jpeg_buffer_size = 4 * MAX_JPEG;
    ESP_LOGI("camera", "VGA-PROBE capture only: no RF or display. %s Q=%d, target %d attempts/s,"
             " oversized above %u B", setting, config.jpeg_quality, PROBE_HZ, (unsigned)MAX_JPEG);
    esp_err_t err;
    while ((err = esp_camera_init(&config)) == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW("camera", "VGA-PROBE needs a JPEG camera. Retrying in 5 s");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    ESP_ERROR_CHECK(err);
#ifdef CONFIG_A3_PROBE_SWEEP
    const unsigned boot = esp_random();
    probe_loopback();
#endif
    static camera_scene_t scene;
    char suffix[56] = "";
    for (;;) {
#ifdef CONFIG_A3_PROBE_SWEEP
        int quality = probe_sweep_quality(sweep);
        if (!prepare_quality(quality, config.fb_count)) {
            ESP_LOGW("camera", "VGA-PROBE could not prepare Q%d. No sample recorded. Retrying in 1 s", quality);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        snprintf(suffix, sizeof(suffix), " sweep=%" PRIu32 " step=%u boot=%u",
                 sweep.round, sweep.step, boot);
        ESP_LOGI("camera", "SCENE start VGA-PROBE quality=%d%s", quality, suffix);
#else
        int quality = config.jpeg_quality;
        ESP_LOGI("camera", "SCENE start VGA-PROBE");
#endif
        memset(&scene, 0, sizeof(scene));
        unsigned max_gap;
        int64_t elapsed = sample_window(&scene, &max_gap);
        ESP_LOGI("camera", "SCENE ms=%" PRId64 " samples=%" PRIu32 " invalid=%" PRIu32
                 " oversized=%" PRIu32 " jpeg_bytes=%" PRIu64 " p95_bytes=%" PRId64
                 " max_bytes=%" PRIu32 " width=%d height=%d quality=%d max_gap_slots=%u%s",
                 elapsed / 1000, scene.samples, scene.invalid, scene.oversized, scene.jpeg_bytes,
                 camera_scene_p95(&scene), scene.max_bytes, VGA_JPEG_WIDTH, VGA_JPEG_HEIGHT, quality,
                 max_gap, suffix);
#ifdef CONFIG_A3_PROBE_SWEEP
        probe_sweep_advance(&sweep);
#endif
    }
}
#endif
