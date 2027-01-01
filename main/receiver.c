#include "video.h"
#include "display_window.h"
#include "fhss.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>

static QueueHandle_t free_frames, images;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;
typedef struct {
    assembly_counts_t assembly;
    uint32_t queue_dropped;
} rx_counts_t;
static struct { uint32_t packets; unsigned mhz; uint16_t channels_seen; rx_counts_t counts; } link_stats;

static void update_channel(unsigned mhz)
{
    portENTER_CRITICAL(&stats_lock);
    link_stats.mhz = mhz;
    portEXIT_CRITICAL(&stats_lock);
}

static unsigned discard_pending_picture(void)
{
    picture_t old;
    if (!xQueueReceive(images, &old, 0)) return 0;
    xQueueSend(free_frames, &old.jpeg, portMAX_DELAY);
    return 1;
}

static void lcd_task(void *arg)
{
    display_init();
    uint16_t rx_mv = battery_read_mv();
    uint32_t drawn = 0, errors = 0, last_id = 0, report_drawn = 0;
    int last_rssi = 0;
    unsigned fps10 = 0;
    uint16_t last_tx_mv = 0;
    int64_t last_draw = 0;
    portENTER_CRITICAL(&stats_lock);
    unsigned mhz = link_stats.mhz;
    portEXIT_CRITICAL(&stats_lock);
    screen_state_t state = mhz ? SCREEN_WAIT_VIDEO : SCREEN_WAIT_RADIO;
    display_paint(state, 0, 0, rx_mv, 0, mhz, drawn);
    int64_t report = esp_timer_get_time();
    display_window_t window = display_window_begin(report);
    portENTER_CRITICAL(&stats_lock);
    rx_counts_t baseline = link_stats.counts;
    portEXIT_CRITICAL(&stats_lock);
    for (;;) {
        picture_t p;
        bool available = xQueueReceive(images, &p, pdMS_TO_TICKS(50)) == pdTRUE;
        if (available) {
            display_frame_times_t times = {.first_fragment_us = p.first_fragment_us,
                .assembled_us = p.assembled_us, .dequeued_us = esp_timer_get_time()};
            bool verified = esp_rom_crc32_le(0, p.jpeg, p.length) == p.crc32;
            bool decoded = verified && display_decode(&p);
            xQueueSend(free_frames, &p.jpeg, portMAX_DELAY);
            if (decoded) {
                rx_mv = battery_read_mv();
                times.paint_start_us = esp_timer_get_time();
                display_paint(SCREEN_LIVE, fps10, p.tx_mv, rx_mv, p.rssi, p.mhz, drawn + 1);
                times.displayed_us = esp_timer_get_time();
                display_window_add_frame(&window, p.length, &times);
                if (state != SCREEN_LIVE) ESP_LOGI("screen", "LIVE frame=%" PRIu32 " MHz=%u", p.id, p.mhz);
                last_draw = times.displayed_us;
                last_id = p.id;
                last_rssi = p.rssi;
                last_tx_mv = battery_percent(p.tx_mv) < 0 ? 0 : p.tx_mv;
                state = SCREEN_LIVE;
                drawn++;
            } else errors++;
        }
        int64_t now = esp_timer_get_time();
        uint32_t packets;
        portENTER_CRITICAL(&stats_lock);
        uint16_t channels = link_stats.channels_seen;
        rx_counts_t counts = link_stats.counts;
        packets = link_stats.packets;
        mhz = link_stats.mhz;
        portEXIT_CRITICAL(&stats_lock);
        bool report_due = now-report >= 1000000;
        if (report_due) rx_mv = battery_read_mv();
        bool lost_video = state == SCREEN_LIVE && (!mhz || now-last_draw >= 350000);
        screen_state_t waiting = mhz ? SCREEN_WAIT_VIDEO : SCREEN_WAIT_RADIO;
        if (lost_video || (state != SCREEN_LIVE && (state != waiting || report_due))) {
            state = waiting;
            if (!report_due) rx_mv = battery_read_mv();
            display_paint(state, 0, 0, rx_mv, 0, mhz, drawn);
            if (lost_video) ESP_LOGW("screen", "WAIT no fresh frame");
        }
        if (report_due) {
            fps10 = (unsigned)((drawn-report_drawn)*10000000LL/(now-report));
            bool live = state == SCREEN_LIVE;
            char rssi_label[12] = "--";
            char mhz_label[12] = "--";
            if (live) snprintf(rssi_label, sizeof(rssi_label), "%d", last_rssi);
            if (mhz) snprintf(mhz_label, sizeof(mhz_label), "%u", mhz);
            ESP_LOGI("screen", "LCD frames=%" PRIu32 " last=%" PRIu32 " fps=%u.%u packets=%" PRIu32
                     " errors=%" PRIu32 " RSSI=%s live=%d MHz=%s channels=0x%04x battery_mV=%u/%u", drawn, last_id, fps10/10, fps10%10,
                     packets, errors, rssi_label, live, mhz_label, channels, live ? last_tx_mv : 0, rx_mv);
            report = now;
            report_drawn = drawn;
        }
        if (now - window.start_us >= 60000000) {
            ESP_LOGI("screen", "WINDOW ms=%lld displayed=%" PRIu32 " max_gap_ms=%lld jpeg_bytes=%" PRIu32
                     " assembled=%" PRIu32 " xor_repaired=%" PRIu32 " partial_abandoned=%" PRIu32 " queue_dropped=%" PRIu32
                     " rx_assembly_us=%" PRId64 " rx_queue_us=%" PRId64 " rx_decode_us=%" PRId64 " rx_paint_us=%" PRId64,
                     (long long)((now - window.start_us) / 1000), window.frames,
                     (long long)(display_window_max_gap(&window, now) / 1000), window.jpeg_bytes,
                     counts.assembly.assembled - baseline.assembly.assembled,
                     counts.assembly.xor_repaired - baseline.assembly.xor_repaired,
                     counts.assembly.partial_abandoned - baseline.assembly.partial_abandoned,
                     counts.queue_dropped - baseline.queue_dropped,
                     window.assembly_us, window.queue_us, window.decode_us, window.paint_us);
            baseline = counts;
            window = display_window_begin(now);
        }
    }
}

void receiver_run(void)
{
    free_frames = xQueueCreate(3, sizeof(uint8_t *));
    images = xQueueCreate(1, sizeof(picture_t));
    ESP_ERROR_CHECK(free_frames && images ? ESP_OK : ESP_ERR_NO_MEM);
    for (int i = 0; i < 3; i++) {
        uint8_t *buf = heap_caps_malloc(MAX_JPEG, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_ERROR_CHECK(buf ? ESP_OK : ESP_ERR_NO_MEM);
        xQueueSend(free_frames, &buf, portMAX_DELAY);
    }
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(lcd_task, "lcd", 8192, NULL, 5, NULL, 1) == pdPASS
                    ? ESP_OK : ESP_ERR_NO_MEM);
    radio_init(true);
    unsigned mhz = radio_channel(0);
    // A nonzero frequency is published only after the initial SetRx succeeds.
    update_channel(mhz);
    assembly_t frame = {0};
    xQueueReceive(free_frames, &frame.jpeg, portMAX_DELAY);
    int64_t last_yield = esp_timer_get_time(), last_rx = 0, first_fragment_us = 0;
    int64_t next_probe = last_yield + 1000000;
    int frame_rssi = 0;
#ifdef CONFIG_A3_FHSS
    fhss_rx_t hopping = {0};
#endif
    for (;;) {
        video_packet_t p;
        int64_t now = esp_timer_get_time();
        unsigned queue_dropped = 0;
        bool received;
        if (!radio_read(&p, &received)) goto radio_fault;
        if (received || now >= next_probe) {
            if (!received && !radio_listening()) goto radio_fault;
            next_probe = now + 1000000;
        }
#ifdef CONFIG_A3_FHSS
        received = received && mhz == radio_channel(p.frame_id);
#endif
        fragment_result_t result = FRAGMENT_IGNORED;
        if (received) {
            bool new_frame = !frame.active || frame.session != p.session || frame.frame_id != p.frame_id;
            result = assemble_fragment(&frame, &p);
            if (new_frame && result != FRAGMENT_IGNORED) {
                first_fragment_us = now;
                if (!radio_packet_rssi(&frame_rssi)) {
                    if (result == FRAME_READY) queue_dropped++;
                    goto radio_fault;
                }
            }
        }
        // Duplicates and stale parity must not delay rendezvous or retune the receiver.
        if (result != FRAGMENT_IGNORED) last_rx = now;
        if (result == FRAME_READY) {
            int64_t assembled_us = esp_timer_get_time();
            queue_dropped += discard_pending_picture();
            uint8_t *next;
            if (xQueueReceive(free_frames, &next, 0)) {
                picture_t ready = {.jpeg = frame.jpeg, .length = frame.length, .tx_mv = p.battery_mv,
                    .id = p.frame_id, .crc32 = frame.crc32, .rssi = frame_rssi, .mhz = mhz,
                    .first_fragment_us = first_fragment_us, .assembled_us = assembled_us};
                frame.jpeg = next;
                xQueueSend(images, &ready, portMAX_DELAY);
            } else queue_dropped++;
        }
        if (received) {
            portENTER_CRITICAL(&stats_lock);
            link_stats.packets++;
            link_stats.channels_seen |= (uint16_t)(1u << ((mhz - 2405) / 5));
            link_stats.counts.assembly = frame.counts;
            link_stats.counts.queue_dropped += queue_dropped;
            portEXIT_CRITICAL(&stats_lock);
            queue_dropped = 0;
        }
#ifdef CONFIG_A3_FHSS
        unsigned target;
        if (result != FRAGMENT_IGNORED) {
            target = fhss_on_fragment(&hopping, &p, result == FRAME_READY, now);
        } else {
            target = fhss_on_silence(&hopping, mhz, now, now - last_rx);
        }
        if (target != mhz) {
            if (!radio_tune(target) || !radio_listen()) goto radio_fault;
            mhz = target;
            update_channel(mhz);
        }
#endif
        if (now-last_yield > 12000 || now-last_rx > 5000) {
            vTaskDelay(1);
            last_yield = now;
        } else esp_rom_delay_us(45);
        continue;

radio_fault:
        // Retain the session and frame ID so a late tail cannot finish an
        // interrupted assembly. The next newer frame resets seen[] and parity.
        if (frame.active && !frame.complete) {
            frame.counts.partial_abandoned++;
            frame.complete = true;
        }
        queue_dropped += discard_pending_picture();
        portENTER_CRITICAL(&stats_lock);
        link_stats.mhz = 0;
        link_stats.counts.assembly = frame.counts;
        link_stats.counts.queue_dropped += queue_dropped;
        portEXIT_CRITICAL(&stats_lock);
        radio_recover(true);
        mhz = radio_channel(0);
        update_channel(mhz);
#ifdef CONFIG_A3_FHSS
        hopping = (fhss_rx_t){0};
#endif
        last_rx = 0;
        last_yield = esp_timer_get_time();
        next_probe = last_yield + 1000000;
    }
}
