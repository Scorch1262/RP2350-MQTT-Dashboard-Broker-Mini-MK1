/*
 * Status-Anzeige ueber die WS2812-RGB-LED des RP2350-MINI(ETH).
 *
 *   rot blinkend   W5500 antwortet nicht (Hardwarefehler)
 *   blau blinkend  kein Ethernet-Link (Kabel?)
 *   blau           Link vorhanden, warte auf DHCP
 *   gruen          Broker laeuft (tuerkis: Fallback-IP, weil DHCP fehlschlug)
 *   amber Blitz    MQTT-Nachricht weitergeleitet
 */
#include "hardware/clocks.h"
#include "hardware/pio.h"

#include "config.h"
#include "status_led.h"
#include "ws2812.pio.h"

static PIO      g_pio = pio0;
static int      g_sm = -1;
static uint32_t g_last_rgb = 0xFFFFFFFFu;
static led_mode_t g_mode = LED_BOOT;
static uint64_t g_flash_until;

#define DIM(x) ((uint8_t)((x) / 8)) /* LED ist sehr hell -> abdunkeln */

static void put_rgb(uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t rgb = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (g_sm < 0 || rgb == g_last_rgb) return;
    if (pio_sm_is_tx_fifo_full(g_pio, (uint)g_sm)) return;
    g_last_rgb = rgb;
    uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
    pio_sm_put(g_pio, (uint)g_sm, grb << 8u);
}

void led_init(void)
{
    if (!pio_can_add_program(g_pio, &ws2812_program)) return;
    uint offset = pio_add_program(g_pio, &ws2812_program);
    g_sm = pio_claim_unused_sm(g_pio, false);
    if (g_sm < 0) return;
    uint sm = (uint)g_sm;
    pio_gpio_init(g_pio, PIN_WS2812);
    pio_sm_set_consecutive_pindirs(g_pio, sm, PIN_WS2812, 1, true);
    pio_sm_config c = ws2812_program_get_default_config(offset);
    sm_config_set_sideset_pins(&c, PIN_WS2812);
    sm_config_set_out_shift(&c, false, true, 24);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    int cycles_per_bit = ws2812_T1 + ws2812_T2 + ws2812_T3;
    float div = (float)clock_get_hz(clk_sys) / (800000.0f * (float)cycles_per_bit);
    sm_config_set_clkdiv(&c, div);
    pio_sm_init(g_pio, sm, offset, &c);
    pio_sm_set_enabled(g_pio, sm, true);
    put_rgb(DIM(255), DIM(255), DIM(255));
}

void led_set_mode(led_mode_t mode)
{
    g_mode = mode;
}

void led_flash(uint64_t now_ms)
{
    g_flash_until = now_ms + 60;
}

void led_task(uint64_t now)
{
    bool blink = (now / 400) & 1;
    if (now < g_flash_until && (g_mode == LED_RUNNING || g_mode == LED_FALLBACK)) {
        put_rgb(DIM(255), DIM(150), 0);
        return;
    }
    switch (g_mode) {
    case LED_BOOT:     put_rgb(DIM(200), DIM(200), DIM(200)); break;
    case LED_HW_ERROR: blink ? put_rgb(DIM(255), 0, 0) : put_rgb(0, 0, 0); break;
    case LED_NO_LINK:  blink ? put_rgb(0, 0, DIM(255)) : put_rgb(0, 0, 0); break;
    case LED_DHCP:     put_rgb(0, 0, DIM(255)); break;
    case LED_RUNNING:  put_rgb(0, DIM(200), 0); break;
    case LED_FALLBACK: put_rgb(0, DIM(180), DIM(180)); break;
    }
}
