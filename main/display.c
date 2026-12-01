#include <inttypes.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "video.h"
#include "display_strips.h"

#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "jpeg_decoder.h"

enum {
    LCD_SCK = 12,
    LCD_MOSI = 11,
    LCD_CS = 10,
    LCD_DC = 9,
    LCD_RST = 8,
    LCD_HEIGHT = 240,
    TEXT_ROWS = 12,
    FRAME_BYTES = LCD_HEIGHT * LCD_ROW_BYTES,
    INTERNAL_RESERVE = 32768,
};

static const char *TAG = "lcd_photo";

static bool color_transfer_done(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t *event,
                                void *user_ctx)
{
    BaseType_t wake_task = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)user_ctx, &wake_task);
    return wake_task == pdTRUE;
}

static esp_lcd_panel_handle_t init_panel(SemaphoreHandle_t transfer_done, int max_transfer_bytes)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_SCK,
        .mosi_io_num = LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = max_transfer_bytes,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    const esp_lcd_panel_io_spi_config_t panel_io = {
        .cs_gpio_num = LCD_CS,
        .dc_gpio_num = LCD_DC,
        .pclk_hz = 40 * 1000 * 1000,
        .spi_mode = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .trans_queue_depth = 1,
    };
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &panel_io, &io));
    const esp_lcd_panel_io_callbacks_t callbacks = {
        .on_color_trans_done = color_transfer_done,
    };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io, &callbacks, transfer_done));

    const esp_lcd_panel_dev_config_t config = {
        .reset_gpio_num = LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io, &config, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, false, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    return panel;
}


static uint8_t *pixels, *dma_strips[2];
static bool direct_dma;
static esp_lcd_panel_handle_t panel;
static SemaphoreHandle_t done;

// Five vertical columns; bit zero is the top row.
static const uint8_t letters[][5] = {
    {126,17,17,17,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},
    {127,73,73,73,65},{127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},
    {0,65,127,65,0},{32,64,65,63,1},{127,8,20,34,65},{127,64,64,64,64},
    {127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},{127,9,9,9,6},
    {62,65,81,33,94},{127,9,25,41,70},{70,73,73,73,49},{1,1,127,1,1},
    {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},
    {7,8,112,8,7},{97,81,73,69,67}
};
static const uint8_t digits[][5] = {
    {62,81,73,69,62},{0,66,127,64,0},{66,97,81,73,70},{33,65,69,75,49},{24,20,18,127,16},
    {39,69,69,69,57},{60,74,73,73,48},{1,113,9,5,3},{54,73,73,73,54},{6,73,73,41,30}
};
static void text_line(int y, const char *str)
{
    memset(pixels + y * LCD_ROW_BYTES, 0, TEXT_ROWS * LCD_ROW_BYTES);
    for (int x = 2; *str && x + 5 < VIDEO_W; x += 7, str++) {
        uint8_t symbol[5] = {0};
        const uint8_t *glyph = symbol;
        if (*str >= 'A' && *str <= 'Z') glyph = letters[*str - 'A'];
        else if (*str >= '0' && *str <= '9') glyph = digits[*str - '0'];
        else if (*str == '-') memset(symbol, 8, 5);
        else if (*str == '.') symbol[2] = 64;
        else if (*str == '%') { symbol[0]=99; symbol[1]=19; symbol[2]=8; symbol[3]=100; symbol[4]=99; }
        for (int col = 0; col < 5; col++)
            for (int row = 0; row < 7; row++)
                if (glyph[col] & (1 << row))
                    memset(pixels + (y + row + 2)*LCD_ROW_BYTES + (x+col)*2, 255, 2);
    }
}

void display_init(void)
{
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
    if (heap_caps_get_largest_free_block(caps) >= FRAME_BYTES + INTERNAL_RESERVE)
        pixels = heap_caps_calloc(1, FRAME_BYTES, caps);
    direct_dma = pixels != NULL;
    if (!direct_dma) {
        pixels = heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        dma_strips[0] = heap_caps_malloc(STRIP_BYTES, caps);
    }
    done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(pixels && (direct_dma || dma_strips[0]) && done ? ESP_OK : ESP_ERR_NO_MEM);
    panel = init_panel(done, direct_dma ? FRAME_BYTES : STRIP_BYTES);
    if (!direct_dma && heap_caps_get_largest_free_block(caps) >= STRIP_BYTES + INTERNAL_RESERVE)
        dma_strips[1] = heap_caps_malloc(STRIP_BYTES, caps);
    ESP_LOGI(TAG, "LCD DMA: %s", direct_dma ? "full frame" :
             (dma_strips[1] ? "two strips" : "one strip"));
}

bool display_decode(const picture_t *p)
{
    esp_jpeg_image_cfg_t cfg = {.indata = p->jpeg, .indata_size = p->length, .outbuf = pixels,
        .outbuf_size = FRAME_BYTES, .out_format = JPEG_IMAGE_FORMAT_RGB565,
        .out_scale = JPEG_IMAGE_SCALE_0, .flags.swap_color_bytes = 1};
    esp_jpeg_image_output_t image = {0};
    esp_err_t err = esp_jpeg_decode(&cfg, &image);
    if (err != ESP_OK || image.width != VIDEO_W || image.height != VIDEO_H) {
        ESP_LOGW(TAG, "JPEG decode failed %s, %ux%u", esp_err_to_name(err), image.width, image.height);
        return false;
    }
    return true;
}

static void battery_label(char out[8], uint16_t mv)
{
    int percent = battery_percent(mv);
    if (percent < 0 || percent > 100) strcpy(out, "--");
    else snprintf(out, 8, "%d%%", percent);
}

static void submit_pixels(int y, int rows, const uint8_t *data)
{
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, LCD_WIDTH, y + rows, data));
}

static void wait_for_pixels(void)
{
    ESP_ERROR_CHECK(xSemaphoreTake(done, pdMS_TO_TICKS(200)) ? ESP_OK : ESP_ERR_TIMEOUT);
}

void display_paint(screen_state_t state, unsigned fps10, uint16_t tx_mv, uint16_t rx_mv, int rssi, unsigned mhz,
                   uint32_t screen_frame)
{
    static bool wait_on_panel;
    const bool live = state == SCREEN_LIVE;
    const int rows = !live && wait_on_panel ? 2 * TEXT_ROWS : LCD_HEIGHT;
    char txt[62], tx[8], rx[8];
    battery_label(tx, tx_mv);
    battery_label(rx, rx_mv);
    if (!live && !wait_on_panel) memset(pixels, 0, FRAME_BYTES);
#ifdef CONFIG_A3_FHSS
    const char *mode = "FHSS";
#else
    const char *mode = "FIX";
#endif
    if (state == SCREEN_WAIT_RADIO)
        snprintf(txt, sizeof(txt), "WAIT %s RF INIT 320X240 0.0 FPS", mode);
    else
        snprintf(txt, sizeof(txt), "%s %s %uMHZ 320X240 %u.%u FPS", live ? "LIVE" : "WAIT", mode, mhz,
                 fps10/10, fps10%10);
    text_line(0, txt);
    if (live) snprintf(txt, sizeof(txt), "CAM %s LCD %s RSSI %d DBM N%" PRIu32, tx, rx, rssi, screen_frame);
    else snprintf(txt, sizeof(txt), "CAM -- LCD %s %s N%" PRIu32, rx,
                  state == SCREEN_WAIT_RADIO ? "LOCAL E28" : "WAITING FOR VIDEO", screen_frame);
    text_line(TEXT_ROWS, txt);
    wait_on_panel = !live;
    if (direct_dma) {
        submit_pixels(0, rows, pixels);
        wait_for_pixels();
    } else {
        display_flush_strips(pixels, rows, dma_strips, submit_pixels, wait_for_pixels);
    }
}
