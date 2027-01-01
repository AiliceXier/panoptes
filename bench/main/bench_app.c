// A4 synthetic radio benchmark only. One explicit role per boot.
#include "bench_link.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

enum { LINE_BYTES = 181, QUEUE_DEPTH = 32 };
static QueueHandle_t logs;
static bool lost_record;  // Only the radio task writes or tests this latch.

int64_t bench_now_us(void)
{
    return esp_timer_get_time();
}

void bench_idle_until(int64_t deadline_us)
{
    const int64_t tick_us = 1000000 / configTICK_RATE_HZ;
    for (;;) {
        int64_t remaining = deadline_us - bench_now_us();
        if (remaining <= 0) return;
        if (remaining >= tick_us + 150) vTaskDelay((TickType_t)((remaining - 150) / tick_us));
        else esp_rom_delay_us((uint32_t)remaining);
    }
}

static void logger(void *unused)
{
    (void)unused;
    char line[LINE_BYTES];
    while (xQueueReceive(logs, line, portMAX_DELAY) == pdTRUE) {
        puts(line);
        fflush(stdout);
    }
    vTaskDelete(NULL);
}

void bench_log(const char *line)
{
    if (lost_record) return; // Never print END for a truncated run.
    char record[LINE_BYTES] = {0};
    size_t len = strlen(line);
    if (len >= sizeof(record)) {
        lost_record = true;
        return;
    }
    memcpy(record, line, len);
    if (xQueueSend(logs, record, 0) != pdTRUE) lost_record = true;
}

// No whitespace folding, signs, extra fields or implicit defaults.
static bool parse_command(const char *s, bench_config_t *cfg)
{
    if (strlen(s) < 11 || (strncmp(s, "RX ", 3) && strncmp(s, "TX ", 3)) ||
        !strchr("SMAB", s[3]) || s[4] != ' ' || (s[5] != '0' && s[5] != '1') ||
        s[6] != ' ') return false;
    unsigned seconds;
    if (!strncmp(s + 7, "60 ", 3)) seconds = 60;
    else if (!strncmp(s + 7, "900 ", 4)) seconds = 900;
    else return false;
    const char *p = s + (seconds == 60 ? 10 : 11);
    if (*p == '0') return false;
    uint32_t run = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        unsigned digit = *p - '0';
        if (run > (UINT32_MAX - digit) / 10) return false;
        run = run * 10 + digit;
    }
    if (!run) return false;
    *cfg = (bench_config_t){.tx = s[0] == 'T', .mode = s[3], .hop = s[5] == '1',
                            .seconds = seconds, .run = run};
    return true;
}

static bool read_command(bench_config_t *cfg)
{
    const volatile uint8_t *digest = esp_app_get_description()->app_elf_sha256;
    char hex[65];
    for (unsigned i = 0; i < 32; ++i)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
    // Repeat until the first input byte so opening the port need not reset the board.
    char input[24];
    size_t n = 0;
    for (;;) {
        if (!n) {
            printf("A4 READY elf_sha256=%s\n", hex);
            fflush(stdout);
        }
        uint8_t c;
        int count = uart_read_bytes(UART_NUM_0, &c, 1, pdMS_TO_TICKS(1000));
        if (count == 0 && !n) continue;
        if (count != 1 || !c || n >= sizeof(input) - 1) return false;
        if (c == '\n') {
            input[n] = '\0';
            return parse_command(input, cfg);
        }
        input[n++] = (char)c;
    }
}

void app_main(void)
{
    static const uint8_t camera[6] = {0x28, 0x84, 0x85, 0x88, 0xaa, 0xb4};
    static const uint8_t screen[6] = {0x28, 0x84, 0x85, 0x8f, 0x26, 0xfc};
    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) != ESP_OK || !memcmp(mac, camera, 6) || !memcmp(mac, screen, 6)) {
        puts("A4 ERROR use dedicated bench boards only");
        return;
    }
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    a4_frame_t *frame = heap_caps_malloc(sizeof(*frame), caps);
    uint8_t *payload = heap_caps_malloc(BENCH_BYTES, caps);
    if (!frame || !payload) {
        puts("A4 ERROR bench PSRAM allocation failed");
        goto cleanup;
    }
    if (uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0) != ESP_OK) {
        puts("A4 ERROR bench UART0 unavailable");
        goto cleanup;
    }
    bench_config_t cfg;
    if (!read_command(&cfg)) {
        puts("A4 ERROR invalid bench command, reset to retry");
        goto cleanup;
    }
    logs = xQueueCreate(QUEUE_DEPTH, LINE_BYTES);
    // The dual-core S3 bench uses CPU0 for radio and CPU1 for UART output.
    if (!logs || xTaskCreatePinnedToCore(logger, "bench_log", 4096, NULL, 2, NULL, 1) != pdPASS) {
        puts("A4 ERROR bench logger unavailable");
        goto cleanup;
    }
    bool ok = bench_run(cfg, frame, payload);
    if (!ok || lost_record) {
        // Blocking is allowed once the RF scheduler has stopped.
        char error[LINE_BYTES];
        snprintf(error, sizeof(error), "A4 ERROR %s", lost_record ? "bench log loss" : "bench run failed");
        xQueueSend(logs, error, portMAX_DELAY);
    }
cleanup:
    heap_caps_free(payload);
    heap_caps_free(frame);
}
