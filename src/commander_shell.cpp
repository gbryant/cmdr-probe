/*
 * The commander shell, on the probe's second USB CDC.
 *
 * This is what makes cmdr-probe a real consumer rather than a firmware that
 * merely borrows a display driver. It provides the consumer contract —
 * commander_config() and commander_setup() — owns a CommandRegistry, and runs
 * commander's own UartTransport over a dedicated USB endpoint.
 *
 * It cannot link commander::pico_runner: that runner owns main(), the FreeRTOS
 * configuration and USB, and debugprobe already owns all three. So this file
 * plays the runner's role instead — which is the same arrangement every other
 * runner in commander has, just living in the consumer.
 *
 * The seam that makes it work is the HAL. By defining
 * COMMANDER_PICO_UART_EXTERNAL and implementing hal_uart_* over CDC instance 1,
 * commander's UartTransport works unmodified, and so does every module stream
 * (modules/ConsoleOut.h) — `lcd`, and any future `watch`, land on the shell
 * rather than on the probe's debug UART.
 *
 * CDC instance 0 remains the target's UART bridge, untouched.
 */

#include "FreeRTOS.h"
#include "task.h"

#include "tusb.h"
#include "probe_config.h"
#include "target_status.h"

#include "commander.h"
#include "core/CommandRegistry.h"
#include "core/CmdArgs.h"
#include "core/SystemModule.h"
#include "commander_modules.h"
#include "transport/uart/UartTransport.h"

#define SHELL_CDC 1        // instance 0 is the target UART bridge

// ── The HAL's console, bound to the shell endpoint ───────────────────────────
extern "C" {

void hal_uart_init(uint32_t /*baud*/) { /* TinyUSB is already up */ }

int hal_uart_getchar(uint32_t timeout_ms) {
    if (tud_cdc_n_available(SHELL_CDC)) {
        uint8_t c;
        if (tud_cdc_n_read(SHELL_CDC, &c, 1) == 1) return (int)c;
    }
    if (timeout_ms) vTaskDelay(pdMS_TO_TICKS(timeout_ms));
    if (tud_cdc_n_available(SHELL_CDC)) {
        uint8_t c;
        if (tud_cdc_n_read(SHELL_CDC, &c, 1) == 1) return (int)c;
    }
    return -1;
}

void hal_uart_putchar(char c) {
    if (!tud_cdc_n_connected(SHELL_CDC)) return;     // no client: drop, never block
    tud_cdc_n_write(SHELL_CDC, &c, 1);
    tud_cdc_n_write_flush(SHELL_CDC);
}

void hal_uart_puts(const char *s) {
    if (!s || !tud_cdc_n_connected(SHELL_CDC)) return;
    // Write what fits and drop the rest. A shell client that stops reading must
    // never stall this task — it also pumps the display and, on a probe, delay
    // is the one thing we can't spend.
    size_t len = strlen(s);
    uint32_t room = tud_cdc_n_write_available(SHELL_CDC);
    if (room < len) len = room;
    if (len) {
        tud_cdc_n_write(SHELL_CDC, s, (uint32_t)len);
        tud_cdc_n_write_flush(SHELL_CDC);
    }
}

}  // extern "C"

// ── A probe-specific command: what the target is doing ───────────────────────
class ProbeStatusModule : public IModule {
public:
    const char *name() const override { return "probe"; }
    void init() override {}
    void registerCommands(CommandRegistry &reg) override {
        reg.registerCommand(CMD(
            "probe", "target state as seen from the DAP traffic", I2C_NONE,
            [](const char *, Writer &out, void *) {
                target_status_t st;
                target_status_get(&st);
                out.write("target: "); out.writeln(target_state_name(st.state));
                out.write("  host: ");
                out.writeln(st.host_attached ? "debugger attached" : "no traffic");
                out.write("  DHCSR: 0x"); cmdarg::putHex16(out, (uint16_t)(st.dhcsr >> 16));
                cmdarg::putHex16(out, (uint16_t)st.dhcsr); out.writeln();
                out.write("  DP ID: 0x"); cmdarg::putHex16(out, (uint16_t)(st.dpidr >> 16));
                cmdarg::putHex16(out, (uint16_t)st.dpidr); out.writeln();
                cmdarg::putField(out, "transfers", (int32_t)st.transfers);
                cmdarg::putField(out, "faults",    (int32_t)st.faults);
                cmdarg::putField(out, "DHCSR reads", (int32_t)st.dhcsr_reads);
            },
            nullptr));
    }
};

static ProbeStatusModule  g_probeStatus;
static CommandRegistry    g_registry;
static UartTransport      g_shell;

// ── The consumer contract ────────────────────────────────────────────────────
extern "C" CommanderConfig commander_config() {
    CommanderConfig cfg;
    cfg.uart_baud     = 115200;         // a CDC's "baud" is decorative
    cfg.uart_greeting = PROBE_PRODUCT_STRING " — commander shell. 'help' for commands.";
    cfg.enable_telnet = false;          // no network on this board
    return cfg;
}

extern "C" void commander_setup(CommandRegistry &reg) {
    commander_register_modules(reg);    // cmdr-managed: `help`, `version`, `lcd`
    reg.registerModule(g_probeStatus);  // this board's own: `probe`
}

// ── The runner role ──────────────────────────────────────────────────────────
extern "C" void commander_shell_thread(void *ptr) {
    (void)ptr;
    CommanderConfig cfg = commander_config();

    hal_uart_init(cfg.uart_baud);
    commander_setup(g_registry);
    g_registry.validateIds();

    g_shell.begin(g_registry, cfg.uart_greeting);
    // The runner's contract, which this project takes on by being
    // libraries-only: pump any ticking modules, then run boot commands. Skip
    // these and a cmdr-enabled module compiles and quietly does nothing.
    commander_on_uart_ready(g_shell);
    commander_run_autostart(g_registry);
    UartTransport::taskBody(&g_shell);   // never returns
}
