/*
 * Target state, inferred by watching CMSIS-DAP traffic.
 *
 * The probe is normally a dumb pipe: the host sends DAP commands, we execute
 * SWD transactions and hand back the results. But the host has to *poll* the
 * target's DHCSR (Debug Halting Control and Status Register, 0xE000EDF0) to
 * know whether it's running or halted — that's how a debugger notices a
 * breakpoint — and every one of those reads passes through this firmware.
 *
 * So we read over the host's shoulder: track the MEM-AP address register, and
 * when a read comes back from DHCSR, decode it. Running, halted, stepping and
 * locked-up all fall out of that one register. Bus faults come from the DAP
 * ACK in the response.
 *
 * This costs the debug session nothing — no extra SWD transactions, no
 * interference with the host's link ownership.
 */

#ifndef TARGET_STATUS_H_
#define TARGET_STATUS_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TARGET_IDLE = 0,    // no DAP traffic — no debugger attached
    TARGET_CONNECTED,   // traffic flowing, but no DHCSR read seen yet
    TARGET_RUNNING,     // S_HALT clear — the target is executing
    TARGET_HALTED,      // S_HALT set — breakpoint, or an explicit halt
    TARGET_STEPPING,    // halted with C_STEP set — single-stepping
    TARGET_SLEEPING,    // S_SLEEP set — in WFI/WFE
    TARGET_FAULT,       // S_LOCKUP, or a DAP fault/protocol error
} target_state_t;

typedef struct {
    target_state_t state;
    uint32_t dhcsr;          // last DHCSR value seen (0 if none)
    uint32_t dpidr;          // DP IDCODE, if the connect sequence was seen
    uint32_t transfers;      // DAP transfers executed since boot
    uint32_t faults;         // DAP ACK faults + protocol errors
    uint32_t dhcsr_reads;    // how many DHCSR reads we've decoded
    uint64_t last_traffic_us;
    bool     host_attached;  // traffic within the idle timeout
} target_status_t;

void target_status_init(void);

/*
 * Called from dap_thread() with the request that was just executed and the
 * response about to go back to the host. Parsing only — never blocks, never
 * touches the SWD link.
 */
void target_status_snoop(const uint8_t *req, const uint8_t *resp, uint32_t resp_len);

/* Snapshot for the display task. */
void target_status_get(target_status_t *out);

const char *target_state_name(target_state_t s);

#ifdef __cplusplus
}
#endif

#endif
