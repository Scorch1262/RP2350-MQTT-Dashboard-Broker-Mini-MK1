/*
 * MQTT-Monitor-Dashboard-RP2350 - Board- und Firmware-Konstanten
 *
 * Zielhardware: Seengreat RP2350-MINI(ETH)
 *   - RP2350A, 4 MB Flash
 *   - WIZnet W5500 an SPI0
 *   - WS2812-RGB-LED
 *
 * Pinbelegung laut Seengreat-Schaltplan "RP2350-Eth V1.1".
 */
#pragma once

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif
#define FW_NAME "MQTT-Monitor-Dashboard-RP2350"

/* ---- Pins (Seengreat RP2350-MINI(ETH)) --------------------------------- */
#define W5500_SPI           spi0
#define PIN_W5500_MISO      16
#define PIN_W5500_CS        17
#define PIN_W5500_SCK       18
#define PIN_W5500_MOSI      19
#define PIN_W5500_RST       20
#define PIN_W5500_INT       21
#define PIN_WS2812          25
#define W5500_SPI_HZ        (33u * 1000u * 1000u)

/* ---- W5500-Socket-Aufteilung (der Chip hat genau 8 Hardware-Sockets) --- */
#define SOCK_DHCP           0   /* UDP, DHCP-Client (bleibt fuer Lease-Erneuerung offen) */
#define SOCK_HTTP_FIRST     1   /* Web-Oberflaeche                                       */
#define HTTP_SOCKETS        2
#define SOCK_MQTT_FIRST     3   /* MQTT-Broker: je Socket genau ein Client              */
#define MQTT_MAX_CLIENTS    5

/* ---- Broker-Grenzen ---------------------------------------------------- */
#define MQTT_RXBUF_SIZE         8192   /* max. MQTT-Paketgroesse je Client (Bytes) */
#define MQTT_MAX_SUBS           16     /* Abos je Client                          */
#define MQTT_MAX_TOPIC_LEN      127
#define MQTT_MAX_CLIENT_ID      64
#define MQTT_MAX_RETAINED       48
#define MQTT_RETAIN_MAX_PAYLOAD 512
#define MQTT_WILL_MAX_PAYLOAD   256
#define MQTT_CONNECT_TIMEOUT_MS 10000
#define MQTT_SEND_TIMEOUT_MS    400

/* ---- Monitor (entspricht AppState der Python-Version) ------------------ */
#define MON_MAX_TOPICS          128
#define MON_LOG_CAPACITY        300
#define MON_LOG_API_MAX         200
#define MON_PREVIEW_LIMIT       160
#define MON_PREVIEW_BUF         (MON_PREVIEW_LIMIT + 8)
#define MON_FLASH_CAPACITY      64
#define MON_FLASH_WINDOW_MS     3000

/* ---- HTTP ------------------------------------------------------------- */
#define HTTP_REQ_BUF            2048
#define HTTP_REQ_TIMEOUT_MS     3000
#define HTTP_SEND_TIMEOUT_MS    2000

/* ---- Netzwerk ---------------------------------------------------------- */
#define DHCP_FALLBACK_AFTER_MS  30000
