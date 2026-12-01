#include "video.h"
#include "board_pins.h"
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
};

static bool send_frame(camera_fb_t *fb, uint32_t session, uint32_t id, uint16_t mv)
{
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
    radio_init();
    ESP_ERROR_CHECK(esp_camera_init(&camera));
    sensor_t *sensor = esp_camera_sensor_get();
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    uint32_t session = esp_random(), id = 0;
    int64_t pause_until = 0;
    int quality = camera.jpeg_quality;
    uint16_t mv = 0;
    int64_t report = 0;
    unsigned sent = 0, dropped = 0;
    for (;;) {
        int64_t start = esp_timer_get_time();
        uint8_t command;
        if (uart_read_bytes(UART_NUM_0, &command, 1, 0) == 1 && command == 'p' && !pause_until) {
            pause_until = start + 10000000;
            ESP_LOGI("camera", "BENCH pause RF 10s; capture continues");
        }
        if (pause_until && start >= pause_until) {
            pause_until = 0;
            ESP_LOGI("camera", "BENCH resume RF");
        }
        camera_fb_t *fb = esp_camera_fb_get();
        size_t len = fb ? fb->len : 0;
        bool valid = fb && fb->format == PIXFORMAT_JPEG && fb->width == VIDEO_W && fb->height == VIDEO_H &&
                     len >= 4 && len <= MAX_JPEG && fb->buf[0] == 0xff && fb->buf[1] == 0xd8;
        if (valid) {
#ifdef CONFIG_A3_FHSS
            radio_tune(radio_channel(id));
#endif
            if (!pause_until) {
                if (send_frame(fb, session, id, mv)) sent++;
                else dropped++;
            }
            id++;
        } else dropped++;
        if (fb) esp_camera_fb_return(fb);
        int elapsed = (int)(esp_timer_get_time() - start);
        // Reduce JPEG size (higher quality index = stronger compression) for busy scenes.
        if (sensor && ((id % 8) == 0 || len > MAX_JPEG)) {
            int next = quality;
            if ((len > 9000 || elapsed > 90000) && quality < 42) next += 2;
            else if (len && len < 5200 && elapsed < 65000 && quality > 20) next -= 2;
            if (next != quality && sensor->set_quality(sensor, next) == 0) quality = next;
        }
        if (start - report >= 1000000 || !report) {
            mv = battery_read_mv();
            ESP_LOGI("camera", "TX frame=%" PRIu32 " jpeg=%u bytes sent=%u dropped=%u Q=%d work=%dms battery=%umV",
                     id, (unsigned)len, sent, dropped, quality, elapsed/1000, (unsigned)mv);
            report = start;
        }
        int wait_ms = (int)((66667 - (esp_timer_get_time() - start)) / 1000);
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 1 ? wait_ms : 1));
    }
}
