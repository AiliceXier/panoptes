#include "video.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static i2c_master_dev_handle_t ina;

void battery_init(void)
{
    // Camera SCCB uses I2C1 on GPIO4/5. J4 has its own I2C0 bus.
    i2c_master_bus_config_t bus_cfg = {.i2c_port = I2C_NUM_0, .sda_io_num = 21,
        .scl_io_num = 47, .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true};
    i2c_master_bus_handle_t bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x40,
                               .scl_speed_hz = 100000};
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &cfg, &ina));
    if (i2c_master_probe(bus, 0x40, 20) != ESP_OK) {
        ESP_LOGW("battery", "No INA219 at J4/0x40; battery unavailable");
        ina = NULL;
    }
}

uint16_t battery_read_mv(void)
{
    uint8_t reg = 2, raw[2];
    if (!ina || i2c_master_transmit_receive(ina, &reg, 1, raw, 2, 15) != ESP_OK) return 0;
    unsigned mv = ((((unsigned)raw[0] << 8) | raw[1]) >> 3) * 4;
    return mv >= 2500 && mv <= 4300 ? mv : 0;
}

int battery_percent(uint16_t mv)
{
    // Approximate single-cell Li-ion curve; replace with measured loaded voltages for scoring.
    static const uint16_t volts[] = {3200, 3500, 3650, 3730, 3800, 3860, 3930, 4000, 4070, 4140, 4200};
    if (!mv) return -1;
    if (mv <= volts[0]) return 0;
    for (int i = 1; i <= 10; ++i)
        if (mv <= volts[i]) return (i-1)*10 + (mv-volts[i-1])*10/(volts[i]-volts[i-1]);
    return 100;
}
