# A debug probe with a status screen — RP2350-GEEK

`debugprobe`, plus the target's state on the board's own LCD. Green while the
target runs, yellow when it's halted or stepping, red when the link is broken,
grey when no debugger is attached.

Hardware-confirmed on 2026-08-27: Mac → RP2350-GEEK (CMSIS-DAP) → SWD → Pico 2 W.

## Building and flashing

```bash
cmake -B build -DPROBE_ON_GEEK=1 -DPICO_BOARD=pico2 .
cmake --build build -j8
```

Two prerequisites beyond the usual Pico SDK:

- **`FREERTOS_KERNEL_PATH` must point at a recent FreeRTOS.** The bundled
  `freertos` submodule is V10.4.0, which ships an RP2040 port and no RP2350 one.
  Upstream's hardcoded `set(FREERTOS_KERNEL_PATH .../freertos)` now yields to the
  environment variable so an RP2350 build can find a kernel that has the port.
- **`COMMANDER_PATH`** (default `~/github/commander`) — the LCD driver is
  commander's `st7789` module. This firmware contains no ST7789 register code of
  its own.

Flashing, once the firmware is running:

```bash
openocd -f interface/cmsis-dap.cfg -c "init; cmsis-dap cmd 0x80; exit"   # → BOOTSEL
picotool load build/debugprobe_geek.uf2 -x
```

## Board notes

| Function | Pins |
|----------|------|
| LCD (ST7789, 240×135) | DC 8, CS 9, CLK 10, MOSI 11, RST 12, backlight 25 |
| SWD to target | SWCLK 2, SWDIO 3 |
| UART bridge | TX 4, RX 5 |

The SWD and UART pins are identical to the stock "debugprobe on Pico" config —
Waveshare designed the board around that firmware, so it runs unmodified.

**GP25 is the LCD backlight, not an LED.** The Pico config defines
`PROBE_USB_CONNECTED_LED 25`, so a stock build blinks the backlight as a
connection indicator (observed on hardware before this firmware existed).
`board_geek_config.h` deliberately omits that define so the display owns the pin.

---

## Findings that cost real time

### 1. A swapped SWD pair fails identically at every clock speed

First connection attempt: `Error connecting DP: cannot read IDR`. The probe was
healthy — OpenOCD initialised the CMSIS-DAP interface fine — but no target.

**Cause: SWCLK and SWDIO were swapped between the probe and the target.** Fixing
the two debug lines fixed it immediately.

The diagnostic worth keeping is what ruled out the *other* explanations. The
failure was identical at 5000, 1000, 500 and 200 kHz:

```
=== adapter speed 200 kHz ===
Error: Error connecting DP: cannot read IDR
```

A marginal connection — long wires, poor ground, too fast a clock — gets *better*
as you slow the clock down. A failure that doesn't move at all across a 25×
range isn't a signal-integrity problem; the signals are going to the wrong place.
That distinction turns "check everything" into "check the pinout".

(For the record: the first hypothesis was that the cable was in the wrong one of
the board's two identical 3-pin sockets. It wasn't — the wires were simply
reversed.)

### 2. OpenOCD polls DHCSR through the *banked data* registers

This is the one that made the display wrong in a way that looked plausible.

The status display works by watching the host's own DAP traffic: the debugger has
to poll the target's `DHCSR` (`0xE000EDF0`) to notice a breakpoint, so the probe
can read that value over its shoulder — free, and with no extra SWD transactions.

The first implementation tracked `TAR` (the MEM-AP address register) and decoded
reads of `DRW`. It showed green correctly, and **yellow only ever flickered for a
moment at connect**, never while the target was actually halted.

An OpenOCD `-d4` trace showed why:

```
cmsis_dap.c:828  AP write reg 4 e000edf0      ← TAR = DHCSR, written ONCE
adi_v5_swd.c:639 AP BANK SELECT: 2d11         ← then this, every poll
                 AP BANK SELECT: 4d11
```

Two things are going on:

- **RP2350 is ADIv6.** The DP `SELECT` register holds a full AP *address*, not a
  small bank index: `0x2000` is core 0's AP, `0x4000` is core 1's, and the MEM-AP
  registers live at offset `0xD00` within each. The AP register a transfer
  touches is `(SELECT & ~0xF) | A[3:2]`.
- **The poll loop never re-reads `DRW`.** `BD0..BD3` (offsets `0xD10`–`0xD1C`)
  read the four words of `TAR`'s 16-byte-aligned window *without touching `TAR`*.
  So a debugger watching one address parks `TAR` there once and then reads `BD0`
  forever. `0x2d11` is exactly that: AP `0x2000`, register `0xD10` = BD0.

A snooper that only understands `TAR`/`DRW` therefore decodes the connect
handshake and then goes blind for the entire session — which is precisely the
symptom. Worse, the original code computed a "bank select" of `1` from `0x2d11`
and bailed out early, discarding every poll.

The decoder now resolves the full AP register offset, understands `BD0..BD3` as
reads of the `TAR` window, and keeps a **separate `TAR` shadow per AP** — RP2350
has one AP per core and OpenOCD alternates between them on every poll, so a
single shared shadow was wrong in a second way too.

Reproduce the trace with:

```bash
openocd -d4 -f openocd.cfg 2>&1 | grep -iE 'BANK SELECT|e000edf0'
```

### 3. A FreeRTOS target is asleep most of the time

`S_SLEEP` in DHCSR is set whenever the core is in wait-for-interrupt. A FreeRTOS
target idles there between ticks, so it is the *normal* condition — the first
build gave sleeping its own colour and consequently sat in that colour during
completely ordinary operation, which defeats the point of a traffic light.

A sleeping core is a healthy, free-running core. It now shows a green **RUNNING**
band with `idle - waiting for interrupt` underneath.

Related, and not a small thing: the subtitle originally read `core asleep (WFI)`.
On a board sitting next to a Pico **W**, "WFI" is read as "WiFi" every single
time. Don't abbreviate it.

### 4. Red must mean "broken now", not "a transfer once failed"

Attaching a debugger legitimately produces failed transfers — the dormant-to-SWD
wake sequence and the clearing of sticky error bits both come back not-OK.
Counting any DAP fault as red made a perfectly normal connect flash a red alarm.

A fault now only shows red while *nothing has succeeded since it*. That still
catches a genuinely dead link (a pulled wire keeps failing, with no successes to
clear it) and ignores the handshake.

### 5. debugprobe can't be put into BOOTSEL by software — so we added a way

Stock debugprobe doesn't expose the picoboot reset interface, so `picotool
reboot -f` has no effect (it reports "asked to reboot" and nothing happens) and
every reflash needs the BOOT button. On a board in a case, wired to a target,
that gets old fast.

`ID_DAP_Vendor0` was an empty stub in the CMSIS-DAP vendor command table, so it's
now "reboot to BOOTSEL", triggered from the host with
`openocd -c "cmsis-dap cmd 0x80"`. The screen shows a purple BOOTSEL card first
so it's obvious what happened.

It's implemented in `src/dap_vendor_geek.c`, and CMake substitutes that for the
CMSIS_5 submodule's `DAP_vendor.c` — the submodule stays pristine and upstream
rebases still work.

---

## What this fork changes upstream

Kept deliberately small so rebasing on a new debugprobe release is easy. Four
edits to existing files:

| File | Change |
|------|--------|
| `CMakeLists.txt` | `FREERTOS_KERNEL_PATH` from the environment; the `PROBE_ON_GEEK` build |
| `src/probe_config.h` | select `board_geek_config.h` |
| `src/tusb_edpt_handler.c` | one `target_status_snoop()` call after `DAP_ExecuteCommand` |
| `src/main.c` | start the display task; `target_status_init()` |

Everything else is new files: `include/board_geek_config.h`,
`src/target_status.{c,h}`, `src/status_display.cpp`, `src/dap_vendor_geek.c`.

## Not done yet

- A commander shell on a second USB CDC (`CFG_TUD_CDC` 1 → 2), so the probe
  answers `lcd`, `status` and `bootloader` on its own console.
- The standalone sampling profiler and ITM trace tiers — see
  `commander/docs/probe-display.md`.
- `DAP_ExecuteCommands` (0x7F) batches aren't parsed. OpenOCD hasn't been
  observed routing DHCSR polls through them, but if a host does, state would sit
  on CONNECTED rather than resolving.
