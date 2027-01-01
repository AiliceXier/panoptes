#include "video.h"
#include "battery_sample.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static portMUX_TYPE sample_lock = portMUX_INITIALIZER_UNLOCKED;
static battery_sample_t latest;
enum { INA_ADDRESS = 0x40 };

static void battery_task(void *arg)
{
    (void)arg;
    // Camera SCCB uses I2C1 on GPIO4/5. J4 has its own I2C0 bus.
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t ina;
    i2c_master_bus_config_t bus_cfg = {.i2c_port = I2C_NUM_0, .sda_io_num = 21,
        .scl_io_num = 47, .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true};
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGW("battery", "J4 bus unavailable: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = INA_ADDRESS,
                               .scl_speed_hz = 100000};
    err = i2c_master_bus_add_device(bus, &cfg, &ina);
    if (err != ESP_OK) {
        ESP_LOGW("battery", "J4 device unavailable: %s", esp_err_to_name(err));
        i2c_del_master_bus(bus);
        vTaskDelete(NULL);
        return;
    }

    bool present = false;
    bool first = true;
    for (;;) {
        TickType_t start = xTaskGetTickCount();
        battery_sample_t sample = {.started_us = esp_timer_get_time()};
        bool previous = present;
        // Probe only while absent, so an unplugged board doesn't log a read error every second.
        if (present || i2c_master_probe(bus, INA_ADDRESS, 20) == ESP_OK) {
            uint8_t reg = 2, raw[2];
            present = i2c_master_transmit_receive(ina, &reg, 1, raw, 2, 15) == ESP_OK;
            if (present) sample.mv = battery_bus_mv(raw);
        }
        portENTER_CRITICAL(&sample_lock);
        latest = sample;
        portEXIT_CRITICAL(&sample_lock);
        if (first || present != previous) {
            if (present) ESP_LOGI("battery", "INA219 responding at J4/0x40");
            else ESP_LOGW("battery", "No INA219 at J4/0x40; retrying on sample");
            first = false;
        }
        // Start each period from this attempt; a delayed bus must not cause catch-up bursts.
        xTaskDelayUntil(&start, pdMS_TO_TICKS(BATTERY_PERIOD_MS));
    }
}

void battery_init(void)
{
    if (xTaskCreatePinnedToCore(battery_task, "battery", 3584, NULL, tskIDLE_PRIORITY + 1,
                                NULL, 1) != pdPASS)
        ESP_LOGW("battery", "J4 task unavailable; continuing without battery readings");
}

uint16_t battery_read_mv(void)
{
    portENTER_CRITICAL(&sample_lock);
    battery_sample_t sample = latest;
    portEXIT_CRITICAL(&sample_lock);
    return battery_sample_mv(sample, esp_timer_get_time());
}

int battery_percent(uint16_t mv)
{
    // Approximate single-cell Li-ion curve; replace with measured loaded voltages for scoring.
    static const uint16_t volts[] = {3200, 3500, 3650, 3730, 3800, 3860, 3930, 4000, 4070, 4140, 4200};
    if (!battery_valid_mv(mv)) return -1;
    if (mv <= volts[0]) return 0;
    for (int i = 1; i <= 10; ++i)
        if (mv <= volts[i]) return (i-1)*10 + (mv-volts[i-1])*10/(volts[i]-volts[i-1]);
    return 100;
}
