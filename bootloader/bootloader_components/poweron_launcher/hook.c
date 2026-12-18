// Bootloader hook: on a power-on or reset-button reset, erase otadata so
// the bootloader falls back to the factory partition (the launcher).
// Software resets (the launcher starting an app, or an app restarting
// itself) and deep sleep wakeups leave otadata alone, so the app boots.

#include "esp_log.h"
#include "esp_rom_sys.h"
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

// From bootloader_flash_priv.h, which pulls in headers PlatformIO does not
// put on the bootloader include path.
esp_err_t bootloader_flash_read(size_t src_addr, void *dest, size_t size, bool allow_decrypt);
esp_err_t bootloader_flash_erase_range(uint32_t start_addr, uint32_t size);

#define OTADATA_OFFSET 0xE000
#define OTADATA_SIZE   0x2000

static const char *TAG = "launcher_hook";

// Referenced with -u by the bootloader link so this file is not dropped.
void bootloader_hooks_include(void) {}

void bootloader_after_init(void)
{
    soc_reset_reason_t reason = esp_rom_get_reset_reason(0);
    if (reason != RESET_REASON_CHIP_POWER_ON) {
        return;
    }
    uint32_t word = 0xFFFFFFFF;
    if (bootloader_flash_read(OTADATA_OFFSET, &word, sizeof(word), false) == ESP_OK && word == 0xFFFFFFFF) {
        uint32_t word2 = 0xFFFFFFFF;
        bootloader_flash_read(OTADATA_OFFSET + 0x1000, &word2, sizeof(word2), false);
        if (word2 == 0xFFFFFFFF) {
            return;  // already blank, save a flash erase
        }
    }
    ESP_LOGI(TAG, "power-on reset: booting launcher");
    bootloader_flash_erase_range(OTADATA_OFFSET, OTADATA_SIZE);
}
