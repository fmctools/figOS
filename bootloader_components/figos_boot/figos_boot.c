// figOS's bootloader hooks (ESP-IDF bootloader_hooks.h).
//
// The flash chip gets its own software reset at every boot (66h, 99h: what ESP-IDF sends after a brownout): a soft reset
// leaves the chip as it was, and this costs 50 µs. It didn't cause the silent USB after restarts (design/os/foundation.md, "Recovering a board over USB").
#include "bootloader_flash.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

void bootloader_hooks_include(void) {}       // (makes the linker keep this file: the hooks are weak)

static int flashReset = -1;

void bootloader_before_init(void)
{
    // (no BSS, logging or flash driver yet: the command goes straight through SPI1 as the ROM left it)
    flashReset = bootloader_flash_reset_chip() == ESP_OK;
    esp_rom_delay_us(50);                    // tRST: the GD25Q256 is ready ~30 µs after 99h
}

void bootloader_after_init(void)
{
    ESP_LOGI("figos_boot", "reset reason %d (cpu 0); flash chip reset %s", (int)esp_rom_get_reset_reason(0),
             flashReset == 1 ? "done" : flashReset == 0 ? "skipped (the flash host wasn't idle)" : "not run");
}
