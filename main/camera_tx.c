#include "video.h"
#include "board_pins.h"
#include "camera_quality.h"
#include "camera_scene.h"
#include "camera_vga_probe.h"
#include "esp_camera.h"
#include "esp_random.h"
#include "driver/uart.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <string.h>

static const camera_config_t camera = {
    .pin_pwdn = CAM_PWDN, .pin_reset = CAM_RESET, .pin_xclk = CAM_XCLK, .pin_pclk = CAM_PCLK,
    .pin_vsync = CAM_VSYNC, .pin_href = CAM_HREF, .pin_sccb_sda = CAM_SDA, .pin_sccb_scl = CAM_SCL,
    .pin_d0 = CAM_D0, .pin_d1 = CAM_D1, .pin_d2 = CAM_D2, .pin_d3 = CAM_D3,
    .pin_d4 = CAM_D4, .pin_d5 = CAM_D5, .pin_d6 = CAM_D6, .pin_d7 = CAM_D7,
    .xclk_freq_hz = 20000000, .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_JPEG, .frame_size = FRAMESIZE_QVGA, .jpeg_quality = 26,
    .fb_count = 2, .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_LATEST,
    // Keep room to observe and adapt to JPEGs above the wireless frame limit.
    .jpeg_buffer_size = 2 * MAX_JPEG,
};

static bool send_frame(camera_fb_t *fb, uint32_t session, uint32_t id, uint16_t mv)
{
#ifdef CONFIG_A3_FHSS
    if (!radio_tune(radio_channel(id))) return false;
#endif
    video_packet_t p = {.session = session, .frame_id = id, .crc32 = esp_rom_crc32_le(0, fb->buf, fb->len),
        .jpeg_len = fb->len, .battery_mv = mv, .magic = VIDEO_MAGIC, .version = VIDEO_VERSION};
    uint8_t parity[CHUNK] = {0};
    unsigned count = part_count(fb->len);
    for (p.part = 0; p.part < count; p.part++) {
        size_t offset = p.part * CHUNK;
        size_t len = fb->len - offset;
        if (len > CHUNK) len = CHUNK;
        memcpy(p.data, fb->buf + offset, len);
        if (len < CHUNK) memset(p.data + len, 0, CHUNK - len);
        xor_bytes(parity, p.data, len);
        if (!radio_send(&p)) return false;
        esp_rom_delay_us(180);
    }
    memcpy(p.data, parity, CHUNK);
#ifdef CONFIG_A3_FHSS
    // Also marks the hop boundary. Repeat on the old channel for receivers missing the tail.
    if (!radio_send(&p)) return false;
    esp_rom_delay_us(500);
#endif
    return radio_send(&p);
}

void camera_run(void)
{
#ifdef CONFIG_A3_VGA_PROBE
    camera_vga_probe(&camera);
    return;
#endif
    radio_init(false);
    // esp32-camera 2.1.9 releases its SCCB and camera resources after a failed
    // probe. Missing sensors and sensors without JPEG share this return code.
    esp_err_t err;
    while ((err = esp_camera_init(&camera)) == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW("camera", "No supported JPEG sensor ready. Check the OV2640 and DVP ribbon "
                 "with power off. Retrying in 5 s");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    ESP_ERROR_CHECK(err);
    ESP_LOGI("camera", "QVGA JPEG sensor ready");
    sensor_t *sensor = esp_camera_sensor_get();
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    uint32_t session = esp_random(), id = 0;
    int64_t pause_until = 0;
    int quality = camera.jpeg_quality;
    camera_quality_window_t quality_window = {0};
    int64_t report = esp_timer_get_time(), last_sent_id = -1;
    unsigned sent = 0, dropped = 0, last_length = 0;
    unsigned report_sent = 0, report_bytes = 0;
    unsigned capture_calls = 0, tx_attempts = 0;
    int64_t capture_wait_us = 0, tx_work_us = 0;
    static camera_scene_t scene;
    int64_t scene_start = -1;
    for (;;) {
        int64_t start = esp_timer_get_time();
        uint8_t command;
        if (uart_read_bytes(UART_NUM_0, &command, 1, 0) == 1) {
            if (command == 'p' && !pause_until) {
                pause_until = start + 10000000;
                ESP_LOGI("camera", "BENCH pause RF 10s; capture continues");
            } else if (command == 's' && scene_start < 0) {
                memset(&scene, 0, sizeof(scene));
                scene_start = start;
                ESP_LOGI("camera", "SCENE start");
            } else if (command == 's') {
                ESP_LOGI("camera", "SCENE busy");
            }
        }
        if (pause_until && start >= pause_until) {
            pause_until = 0;
            ESP_LOGI("camera", "BENCH resume RF");
        }
        int64_t capture_start = esp_timer_get_time();
        camera_fb_t *fb = esp_camera_fb_get();
        int64_t capture_end = esp_timer_get_time();
        capture_calls++;
        capture_wait_us += capture_end - capture_start;
        size_t len = fb ? fb->len : 0;
        bool jpeg = fb && fb->format == PIXFORMAT_JPEG && fb->width == VIDEO_W && fb->height == VIDEO_H &&
                    len >= 4 && fb->buf[0] == 0xff && fb->buf[1] == 0xd8;
        int64_t scene_duration = scene_start >= 0 ? capture_end - scene_start : -1;
        int64_t tx_us = 0;
        bool transmitted = false, radio_fault = false;
        if (jpeg && len <= MAX_JPEG) {
            if (!pause_until) {
                int64_t tx_start = esp_timer_get_time();
                transmitted = send_frame(fb, session, id, battery_read_mv());
                tx_us = esp_timer_get_time() - tx_start;
                tx_attempts++;
                tx_work_us += tx_us;
                if (transmitted) {
                    last_sent_id = id;
                    last_length = (unsigned)len;
                    sent++;
                    report_bytes += last_length;
                } else {
                    dropped++;
                    radio_fault = true;
                }
            }
            id++;
        } else dropped++;
        if (fb) esp_camera_fb_return(fb);
        int64_t now = esp_timer_get_time();
        int elapsed = (int)(now - start);
        if (sensor) {
            int next = camera_quality_next(&quality_window, quality, jpeg ? len : 0,
                                           transmitted, tx_us, elapsed);
            if (next != quality && sensor->set_quality(sensor, next) == 0) quality = next;
        }
        if (scene_duration >= 0) {
            camera_scene_add(&scene, jpeg ? (uint32_t)len : 0);
            if (scene_duration >= SCENE_DURATION_US) {
                ESP_LOGI("camera", "SCENE ms=%lld samples=%" PRIu32 " invalid=%" PRIu32 " oversized=%" PRIu32
                         " jpeg_bytes=%" PRIu64 " p95_bytes=%" PRId64 " max_bytes=%" PRIu32,
                         (long long)(scene_duration/1000), scene.samples, scene.invalid, scene.oversized,
                         scene.jpeg_bytes, camera_scene_p95(&scene), scene.max_bytes);
                scene_start = -1;
            }
        }
        if (now - report >= 1000000) {
            uint16_t mv = battery_read_mv();
            ESP_LOGI("camera", "TX frame=%" PRId64 " jpeg=%u bytes sent=%u dropped=%u Q=%d work=%dms battery=%umV"
                     " next=%" PRIu32 " interval_ms=%lld sent_delta=%u jpeg_bytes=%u"
                     " capture_calls=%u capture_wait_us=%" PRId64 " tx_attempts=%u tx_work_us=%" PRId64,
                     last_sent_id, last_length, sent, dropped, quality, elapsed/1000, (unsigned)mv,
                     id, (long long)((now-report)/1000), sent-report_sent, report_bytes,
                     capture_calls, capture_wait_us, tx_attempts, tx_work_us);
            report = now;
            report_sent = sent;
            report_bytes = 0;
            capture_calls = 0;
            capture_wait_us = 0;
            tx_attempts = 0;
            tx_work_us = 0;
        }
        // The camera owns the buffer again and the interrupted frame ID is retired.
        if (radio_fault) radio_recover(false);
        int wait_ms = (int)((66667 - (esp_timer_get_time() - start)) / 1000);
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 1 ? wait_ms : 1));
    }
}
