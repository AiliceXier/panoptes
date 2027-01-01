#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "video.h"

static void log_firmware(const char *role)
{
    const esp_app_desc_t *app = esp_app_get_description();
    // elf2image fills this descriptor after linking. Read the bytes from flash.
    const volatile uint8_t *digest = app->app_elf_sha256;
    static const char hex[] = "0123456789abcdef";
    char elf_sha256[2 * sizeof(app->app_elf_sha256) + 1];
    for (size_t i = 0; i < sizeof(app->app_elf_sha256); ++i) {
        uint8_t byte = digest[i];
        elf_sha256[2 * i] = hex[byte >> 4];
        elf_sha256[2 * i + 1] = hex[byte & 15];
    }
    elf_sha256[sizeof(elf_sha256) - 1] = '\0';
#if defined(CONFIG_A3_PROBE_SWEEP)
    const char *mode = "VGA-SWEEP";
#elif defined(CONFIG_A3_VGA_PROBE)
    const char *mode = "VGA-PROBE";
#elif defined(CONFIG_A3_FHSS)
    const char *mode = "FHSS";
#else
    char mode[16];
    snprintf(mode, sizeof(mode), "FIX-%u", radio_channel(0));
#endif
    ESP_LOGI("video", "%s board running a3_video mode=%s elf_sha256=%s", role, mode, elf_sha256);
}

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
#ifdef CONFIG_A3_VGA_PROBE
    if (!camera) {
        ESP_LOGE("video", "VGA diagnostics are for the camera board only. Display and radio disabled.");
        return;
    }
    log_firmware("CAMERA");
    camera_run();
#else
    log_firmware(camera ? "CAMERA" : "DISPLAY");
    battery_init();
    radio_bus_init();
    if (camera) camera_run();
    else receiver_run();
#endif
}
