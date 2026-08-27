/*
 * Board configuration for the Waveshare RP2350-GEEK.
 *
 * The GEEK's SWD and UART pins happen to match the stock "debugprobe on Pico"
 * configuration exactly, so the probe half of this file is just those defaults
 * written down. What differs is the display — and one trap:
 *
 *   PROBE_USB_CONNECTED_LED is deliberately NOT defined here. The Pico config
 *   sets it to GP25, and on this board GP25 is the LCD BACKLIGHT. A stock
 *   build therefore blinks the backlight as a connection indicator (confirmed
 *   on hardware). We want that pin for the display, so the LED hook is left
 *   out and the status task owns the backlight instead.
 *
 * Pin data from the CircuitPython board definition and the Waveshare wiki; see
 * docs/geek-lcd.md.
 */

#ifndef BOARD_GEEK_H_
#define BOARD_GEEK_H_

#define PROBE_IO_RAW
#define PROBE_CDC_UART

// ── SWD to the target (3-pin debug connector) ────────────────────────────────
#define PROBE_SM 0
#define PROBE_PIN_OFFSET 2
#define PROBE_PIN_SWCLK (PROBE_PIN_OFFSET + 0) // GP2
#define PROBE_PIN_SWDIO (PROBE_PIN_OFFSET + 1) // GP3

// ── UART bridge to the target (3-pin UART connector) ─────────────────────────
#define PROBE_UART_TX 4
#define PROBE_UART_RX 5
#define PROBE_UART_INTERFACE uart1
#define PROBE_UART_BAUDRATE 115200

// ── 1.14" 240x135 ST7789 LCD (SPI1) ──────────────────────────────────────────
#define PROBE_LCD_SPI      1
#define PROBE_LCD_SCK     10
#define PROBE_LCD_MOSI    11
#define PROBE_LCD_CS       9
#define PROBE_LCD_DC       8
#define PROBE_LCD_RST     12
#define PROBE_LCD_BL      25   // NOT a status LED — see the note above
#define PROBE_LCD_ROTATION 1   // landscape, 240 wide x 135 tall

#define PROBE_PRODUCT_STRING "Debugprobe on RP2350-GEEK (CMSIS-DAP)"

#endif
