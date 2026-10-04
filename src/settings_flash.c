/*
 * Flash-Backend fuer die Einstellungen: letzter 4-KB-Sektor des 4-MB-Flash.
 */
#include <string.h>

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/flash.h"

#include "settings.h"

#define SETTINGS_FLASH_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

_Static_assert(sizeof(settings_t) <= FLASH_PAGE_SIZE, "settings_t passt nicht in eine Flash-Seite");

bool settings_storage_read(settings_t *s)
{
    const uint8_t *src = (const uint8_t *)(XIP_BASE + SETTINGS_FLASH_OFFSET);
    memcpy(s, src, sizeof(*s));
    return true;
}

static uint8_t g_page[FLASH_PAGE_SIZE];

static void do_write(void *param)
{
    (void)param;
    flash_range_erase(SETTINGS_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(SETTINGS_FLASH_OFFSET, g_page, FLASH_PAGE_SIZE);
}

bool settings_storage_write(const settings_t *s)
{
    memset(g_page, 0xFF, sizeof(g_page));
    memcpy(g_page, s, sizeof(*s));
    int rc = flash_safe_execute(do_write, NULL, 1000);
    if (rc != PICO_OK) {
        /* Fallback: Interrupts direkt sperren (nur ein Kern aktiv) */
        uint32_t irq = save_and_disable_interrupts();
        do_write(NULL);
        restore_interrupts(irq);
    }
    settings_t check;
    settings_storage_read(&check);
    return memcmp(&check, s, sizeof(check)) == 0;
}
