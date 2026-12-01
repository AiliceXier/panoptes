#include <string.h>
#include "esp_mac.h"
#include "esp_log.h"
#include "video.h"

void app_main(void)
{
    static const uint8_t camera_mac[6] = {0x28,0x84,0x85,0x88,0xaa,0xb4};
    static const uint8_t display_mac[6] = {0x28,0x84,0x85,0x8f,0x26,0xfc};
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_efuse_mac_get_default(mac));
    bool camera = memcmp(mac, camera_mac, sizeof(mac)) == 0;
    if (!camera && memcmp(mac, display_mac, sizeof(mac)) != 0) {
        ESP_LOGE("video", "Unassigned board %02x:%02x:%02x:%02x:%02x:%02x", MAC2STR(mac));
        return;
    }
    ESP_LOGI("video", "%s board running a3_video", camera ? "CAMERA" : "DISPLAY");
    battery_init();
    if (camera) camera_run();
    else receiver_run();
}
