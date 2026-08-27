/*
 * CMSIS-DAP vendor commands for this probe.
 *
 * Replaces the stub DAP_vendor.c from the CMSIS_5 submodule (swapped in by
 * CMakeLists when PROBE_ON_GEEK is set) so the submodule stays untouched and
 * still rebases cleanly.
 *
 * Vendor0: reboot into BOOTSEL.
 *
 *   Debugprobe firmware doesn't expose the picoboot reset interface, so once
 *   it's running the only way back into the bootloader is the BOOT button —
 *   which on a board in a case, wired to a target, is a genuine nuisance during
 *   development. A vendor command costs nothing and the host can send it with:
 *
 *       openocd -f interface/cmsis-dap.cfg -c "init; cmsis-dap cmd 0x80; exit"
 *
 *   (0x80 is ID_DAP_Vendor0.) The reboot is deferred a beat so the USB response
 *   goes out first and the screen can say what's happening.
 */

#include "DAP_config.h"
#include "DAP.h"

#include <stdbool.h>

static volatile bool bootsel_pending = false;

bool probe_bootsel_pending(void) { return bootsel_pending; }

uint32_t DAP_ProcessVendorCommand(const uint8_t *request, uint8_t *response) {
    uint32_t num = (1U << 16) | 1U;

    *response++ = *request;          // echo the command ID

    switch (*request++) {
        case ID_DAP_Vendor0:         // reboot to BOOTSEL
            bootsel_pending = true;
            *response++ = DAP_OK;
            num++;
            break;

        default:
            break;
    }

    return num;
}
