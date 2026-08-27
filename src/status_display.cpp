/*
 * The probe's own status screen.
 *
 * A traffic light for the target: green while it runs, yellow when it's halted
 * at a breakpoint or stepping, red on a fault — plus the numbers underneath that
 * say why. The state comes from target_status.c, which reads it off the DAP
 * traffic the host is already generating.
 *
 * The panel driver is commander's: modules/display/St7789Module.h over
 * SpiPanel + the shared 5x7 font. Nothing here knows about ST7789 registers.
 */

#include "FreeRTOS.h"
#include "task.h"

#include "probe_config.h"
#include "target_status.h"

#include "modules/display/St7789Module.h"

#include "pico/bootrom.h"
extern "C" bool probe_bootsel_pending(void);

// The GEEK's 1.14" panel. Geometry (135x240 glass on 240x320 of controller RAM)
// is what makes the window offsets come out right — see SpiPanel.
static SpiPanelConfig panel_config() {
    SpiPanelConfig c;
    c.bus      = PROBE_LCD_SPI;
    c.sck      = PROBE_LCD_SCK;
    c.mosi     = PROBE_LCD_MOSI;
    c.cs       = PROBE_LCD_CS;
    c.dc       = PROBE_LCD_DC;
    c.rst      = PROBE_LCD_RST;
    c.bl       = PROBE_LCD_BL;
    c.nativeW  = 135;
    c.nativeH  = 240;
    c.ramW     = 240;
    c.ramH     = 320;
    c.rotation = PROBE_LCD_ROTATION;
    c.hz       = 40000000;
    c.invert   = true;
    return c;
}

static St7789Module lcd(panel_config());

static uint16_t colour_for(target_state_t s) {
    switch (s) {
        // A sleeping core is a HEALTHY, free-running core — a FreeRTOS target
        // sits in the idle task's wait-for-interrupt between ticks, so this is
        // its normal condition, not a state worth its own light. Green, with the
        // detail in the subtitle.
        case TARGET_RUNNING:
        case TARGET_SLEEPING:  return rgb565(0, 190, 60);      // green: free running
        case TARGET_HALTED:    return rgb565(230, 190, 0);     // yellow: at a breakpoint
        case TARGET_STEPPING:  return rgb565(240, 140, 0);     // amber: stepping
        case TARGET_FAULT:     return rgb565(210, 30, 30);     // red: fault or lockup
        case TARGET_CONNECTED: return rgb565(40, 90, 200);     // blue: attached, no state yet
        default:               return rgb565(45, 45, 45);      // grey: nobody home
    }
}

// The big word on the band. Sleeping reads as RUNNING deliberately (see above).
static const char *band_label_for(const target_status_t &st) {
    if (st.state == TARGET_SLEEPING) return "RUNNING";
    return target_state_name(st.state);
}

static const char *subtitle_for(const target_status_t &st) {
    switch (st.state) {
        case TARGET_RUNNING:   return "target executing";
        case TARGET_HALTED:    return "stopped at breakpoint";
        case TARGET_STEPPING:  return "single stepping";
        case TARGET_FAULT:     return (st.dhcsr & (1u << 19)) ? "core locked up"
                                                              : "bus fault on the link";
        // Never abbreviate this to WFI: on a board that has WiFi, "WFI" on a
        // screen is read as WiFi every single time.
        case TARGET_SLEEPING:  return "idle - waiting for interrupt";
        case TARGET_CONNECTED: return "debugger attached";
        default:               return "no debugger attached";
    }
}

// ── Layout (240x135 landscape) ──────────────────────────────────────────────
static constexpr int kBandH = 74;      // the colour band
static constexpr int kDetailY = kBandH + 6;

static void draw_band(const target_status_t &st) {
    uint16_t bg = colour_for(st.state);
    lcd.fillRect(0, 0, lcd.width(), kBandH, bg);

    // Dark text on the light states, white on the dark ones — the amber and
    // yellow bands are far too bright to put white on.
    uint16_t fg = (st.state == TARGET_HALTED || st.state == TARGET_STEPPING ||
                   st.state == TARGET_RUNNING)
                  ? color::kBlack : color::kWhite;

    const char *name = band_label_for(st);
    int w = font5x7::textWidth(name, 3);
    lcd.drawText((lcd.width() - w) / 2, 14, name, fg, bg, 3);

    const char *sub = subtitle_for(st);
    w = font5x7::textWidth(sub, 1);
    lcd.drawText((lcd.width() - w) / 2, 50, sub, fg, bg, 1);
}

static void put_kv(int y, const char *key, uint32_t value, bool hex) {
    char line[40];
    int n = 0;
    while (key[n] && n < 12) { line[n] = key[n]; n++; }
    line[n++] = ' ';
    if (hex) {
        static const char H[] = "0123456789abcdef";
        line[n++] = '0'; line[n++] = 'x';
        for (int i = 7; i >= 0; i--) line[n++] = H[(value >> (i * 4)) & 0xF];
    } else {
        char tmp[11]; int t = 0;
        if (value == 0) tmp[t++] = '0';
        while (value) { tmp[t++] = (char)('0' + value % 10); value /= 10; }
        while (t) line[n++] = tmp[--t];
    }
    line[n] = '\0';
    lcd.fillRect(0, y, lcd.width(), 8, color::kBlack);
    lcd.drawText(4, y, line, color::kGrey, color::kBlack, 1);
}

static void draw_details(const target_status_t &st) {
    put_kv(kDetailY,      "DHCSR",  st.dhcsr,     true);
    put_kv(kDetailY + 12, "DP ID",  st.dpidr,     true);
    put_kv(kDetailY + 24, "xfers",  st.transfers, false);
    put_kv(kDetailY + 36, "faults", st.faults,    false);
}

extern "C" void status_display_thread(void *ptr) {
    (void)ptr;

    lcd.init();
    lcd.fill(color::kBlack);
    lcd.drawText(6, 6, "RP2350-GEEK", color::kWhite, color::kBlack, 2);
    lcd.drawText(6, 30, "CMSIS-DAP probe", color::kCyan, color::kBlack, 1);
    lcd.drawText(6, 46, "waiting for a debugger", color::kGrey, color::kBlack, 1);
    vTaskDelay(pdMS_TO_TICKS(700));

    target_status_t st;
    target_state_t last_state = (target_state_t)0xFF;
    uint32_t last_transfers = 0xFFFFFFFF, last_faults = 0xFFFFFFFF;
    uint32_t last_dhcsr = 0xFFFFFFFF, last_dpidr = 0xFFFFFFFF;
    bool first = true;

    for (;;) {
        // A host asked us to drop into the bootloader (CMSIS-DAP vendor
        // command). Say so on the screen, then go.
        if (probe_bootsel_pending()) {
            lcd.fill(rgb565(90, 40, 140));
            const char *msg = "BOOTSEL";
            lcd.drawText((lcd.width() - font5x7::textWidth(msg, 3)) / 2, 40,
                         msg, color::kWhite, rgb565(90, 40, 140), 3);
            lcd.drawText(20, 80, "waiting for firmware", color::kWhite,
                         rgb565(90, 40, 140), 1);
            vTaskDelay(pdMS_TO_TICKS(400));
            reset_usb_boot(0, 0);
        }

        target_status_get(&st);

        // Repaint the band only when the state actually changes: a full-width
        // fill is milliseconds of SPI, and this task shares a priority with the
        // DAP thread. The details are cheap and refresh whenever they move.
        if (first || st.state != last_state) {
            if (first) lcd.fill(color::kBlack);
            draw_band(st);
            last_state = st.state;
        }
        if (first || st.dhcsr != last_dhcsr || st.dpidr != last_dpidr ||
            st.transfers != last_transfers || st.faults != last_faults) {
            draw_details(st);
            last_dhcsr = st.dhcsr; last_dpidr = st.dpidr;
            last_transfers = st.transfers; last_faults = st.faults;
        }
        first = false;

        vTaskDelay(pdMS_TO_TICKS(120));
    }
}
