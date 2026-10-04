#pragma once
#include <stdint.h>

typedef enum { LED_BOOT, LED_HW_ERROR, LED_NO_LINK, LED_DHCP, LED_RUNNING, LED_FALLBACK } led_mode_t;

void led_init(void);
void led_set_mode(led_mode_t mode);
void led_flash(uint64_t now_ms);
void led_task(uint64_t now_ms);
