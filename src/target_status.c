#include "target_status.h"

#include <string.h>
#include <pico/stdlib.h>

// ── CMSIS-DAP command IDs we care about ─────────────────────────────────────
#define DAP_TRANSFER        0x05
#define DAP_TRANSFER_BLOCK  0x06

// ── Transfer request bits ───────────────────────────────────────────────────
#define XFER_APnDP          (1u << 0)
#define XFER_RnW            (1u << 1)
#define XFER_A_MASK         (3u << 2)      // A[3:2], i.e. register offset / 4
#define XFER_MATCH_VALUE    (1u << 4)
#define XFER_MATCH_MASK     (1u << 5)

// ── Transfer response bits ──────────────────────────────────────────────────
#define ACK_MASK            0x07
#define ACK_OK              0x01
#define ACK_WAIT            0x02
#define ACK_FAULT           0x04
#define RESP_PROTOCOL_ERROR (1u << 3)

// ── Register addresses ──────────────────────────────────────────────────────
//
// The AP register actually being accessed is  (SELECT & ~0xF) | A[3:2]  — the DP
// SELECT register supplies the high bits, the transfer request the low two. On
// ADIv6 (RP2350) SELECT holds a full AP *address*: 0x2000 is core 0's AP, 0x4000
// is core 1's, and the MEM-AP registers sit at offset 0xD00 within each.
//
// The banked data registers matter more than they look. BD0..BD3 (0xD10..0xD1C)
// read the four words at TAR's 16-byte-aligned window WITHOUT touching TAR — so a
// debugger polling one address parks TAR there and then reads BD forever. That is
// exactly what OpenOCD does to watch DHCSR, and a snooper that only understands
// TAR/DRW sees the connect handshake and then goes blind for the whole session.
// (Confirmed from an OpenOCD -d4 trace: "AP BANK SELECT: 2d11" every poll.)
#define DP_DPIDR            0x0            // DP read at A=0
#define DP_SELECT           0x8            // DP write at A=8

#define AP_REG_MASK         0xFFFu
#define AP_CSW_V6           0xD00u
#define AP_TAR_V6           0xD04u
#define AP_DRW_V6           0xD0Cu
#define AP_BD_BASE_V6       0xD10u         // BD0..BD3 = 0xD10, D14, D18, D1C
// ADIv5 targets (an RP2040, say) use the same registers at the bottom of bank 0.
#define AP_CSW_V5           0x000u
#define AP_TAR_V5           0x004u
#define AP_DRW_V5           0x00Cu
#define AP_BD_BASE_V5       0x010u

#define DHCSR_ADDR          0xE000EDF0u
#define DHCSR_C_STEP        (1u << 2)
#define DHCSR_S_HALT        (1u << 17)
#define DHCSR_S_SLEEP       (1u << 18)
#define DHCSR_S_LOCKUP      (1u << 19)

// A debugger that has gone away stops polling; this is how long we wait before
// calling the link idle.
#define IDLE_TIMEOUT_US     (2u * 1000u * 1000u)
// How long a genuinely broken link keeps showing red after the last failure.
#define FAULT_HOLD_US       (3u * 1000u * 1000u)

// One entry per access port. RP2350 has two — one per core — and the host
// alternates between them while polling, each with its own TAR.
#define MAX_APS 4

typedef struct {
    uint32_t base;          // AP address (ADIv6) or APSEL<<24 (ADIv5)
    uint32_t tar;
    bool     tar_valid;
    bool     in_use;
    uint8_t  addr_inc;      // CSW[5:4]
    uint8_t  access_size;   // CSW[2:0]; 2 == 32-bit
    uint32_t dhcsr;
    bool     dhcsr_seen;
} ap_state_t;

static struct {
    uint32_t select;
    uint32_t dpidr;
    uint32_t transfers;
    uint32_t faults;
    uint32_t dhcsr_reads;
    uint64_t last_traffic_us;
    uint64_t last_fault_us;
    uint64_t last_good_us;      // last transfer that came back ACK_OK
    ap_state_t ap[MAX_APS];
} s;

void target_status_init(void) {
    memset(&s, 0, sizeof(s));
}

const char *target_state_name(target_state_t st) {
    switch (st) {
        case TARGET_RUNNING:   return "RUNNING";
        case TARGET_HALTED:    return "HALTED";
        case TARGET_STEPPING:  return "STEPPING";
        case TARGET_SLEEPING:  return "SLEEPING";
        case TARGET_FAULT:     return "FAULT";
        case TARGET_CONNECTED: return "CONNECTED";
        default:               return "IDLE";
    }
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static ap_state_t *ap_for(uint32_t base) {
    for (int i = 0; i < MAX_APS; i++)
        if (s.ap[i].in_use && s.ap[i].base == base) return &s.ap[i];
    for (int i = 0; i < MAX_APS; i++)
        if (!s.ap[i].in_use) {
            s.ap[i].in_use = true;
            s.ap[i].base = base;
            s.ap[i].access_size = 2;
            return &s.ap[i];
        }
    return &s.ap[0];        // more APs than we track: fold onto the first
}

// The full AP register offset this transfer touches.
static uint32_t ap_reg_offset(uint8_t request) {
    return ((s.select & ~0xFu) | (uint32_t)(request & (3u << 2))) & AP_REG_MASK;
}
static uint32_t ap_base_of(uint8_t request) {
    return ((s.select & ~0xFu) | (uint32_t)(request & (3u << 2))) & ~AP_REG_MASK;
}

static bool is_tar(uint32_t reg) { return reg == AP_TAR_V6 || reg == AP_TAR_V5; }
static bool is_csw(uint32_t reg) { return reg == AP_CSW_V6 || reg == AP_CSW_V5; }
static bool is_drw(uint32_t reg) { return reg == AP_DRW_V6 || reg == AP_DRW_V5; }
static bool is_bd (uint32_t reg) {
    return (reg & ~0xFu) == AP_BD_BASE_V6 || (reg & ~0xFu) == AP_BD_BASE_V5;
}

// Address a DRW or BD access lands on, or 0 if we can't say.
static uint32_t access_address(const ap_state_t *ap, uint32_t reg) {
    if (!ap->tar_valid) return 0;
    if (is_drw(reg)) return ap->tar;
    if (is_bd(reg))  return (ap->tar & ~0xFu) + (reg & 0xCu);   // BD indexes the window
    return 0;
}

static void note_read(uint8_t request, uint32_t value) {
    if (!(request & XFER_APnDP)) {
        if ((request & XFER_A_MASK) == DP_DPIDR) s.dpidr = value;
        return;
    }
    ap_state_t *ap = ap_for(ap_base_of(request));
    uint32_t reg = ap_reg_offset(request);

    if (access_address(ap, reg) == DHCSR_ADDR) {
        ap->dhcsr = value;
        ap->dhcsr_seen = true;
        s.dhcsr_reads++;
    }
    // Only DRW moves TAR on; BD reads deliberately leave it alone.
    if (is_drw(reg) && ap->tar_valid) {
        if (ap->addr_inc == 1 && ap->access_size == 2) ap->tar += 4;
        else if (ap->addr_inc != 0)                    ap->tar_valid = false;
    }
}

static void note_write(uint8_t request, uint32_t value) {
    if (!(request & XFER_APnDP)) {
        if ((request & XFER_A_MASK) == DP_SELECT) s.select = value;
        return;
    }
    ap_state_t *ap = ap_for(ap_base_of(request));
    uint32_t reg = ap_reg_offset(request);

    if (is_tar(reg)) {
        ap->tar = value;
        ap->tar_valid = true;
    } else if (is_csw(reg)) {
        ap->addr_inc    = (uint8_t)((value >> 4) & 0x3);
        ap->access_size = (uint8_t)(value & 0x7);
    } else if (is_drw(reg) && ap->tar_valid) {
        if (ap->addr_inc == 1 && ap->access_size == 2) ap->tar += 4;
        else if (ap->addr_inc != 0)                    ap->tar_valid = false;
    }
}

/*
 * DAP_Transfer:
 *   request : 05 | index | count | { req [ + 4 data if write / match ] } * count
 *   response: 05 | count-done | response-byte | { 4 data } * reads-done
 */
static void snoop_transfer(const uint8_t *req, const uint8_t *resp, uint32_t resp_len) {
    if (resp_len < 3) return;

    uint8_t requested = req[2];
    uint8_t done      = resp[1];
    uint8_t status    = resp[2];

    s.transfers += done;
    if ((status & ACK_MASK) != ACK_OK || (status & RESP_PROTOCOL_ERROR)) {
        s.faults++;
        s.last_fault_us = time_us_64();
        for (int i = 0; i < MAX_APS; i++) s.ap[i].tar_valid = false;
    } else if (done > 0) {
        s.last_good_us = time_us_64();
    }

    const uint8_t *rp = &req[3];          // walk the request list
    const uint8_t *dp = &resp[3];         // walk the returned read data
    const uint8_t *resp_end = resp + resp_len;

    for (uint8_t i = 0; i < requested && i < done; i++) {
        uint8_t request = *rp++;
        bool read = (request & XFER_RnW) != 0;

        if (read && !(request & XFER_MATCH_VALUE)) {
            if (dp + 4 > resp_end) return;         // truncated — stop parsing
            note_read(request, le32(dp));
            dp += 4;
        } else if (read) {
            rp += 4;                               // value-match read: match value
        } else {
            note_write(request, le32(rp));
            rp += 4;
        }
    }
}

/*
 * DAP_TransferBlock:
 *   request : 06 | index | count(16) | req | { 4 data } * count (writes only)
 *   response: 06 | count-done(16) | response-byte | { 4 data } * count (reads)
 *
 * Block transfers are bulk memory moves (flashing, register dumps), not DHCSR
 * polling, so we account for them and let the address shadow go rather than
 * tracking every word.
 */
static void snoop_transfer_block(const uint8_t *req, const uint8_t *resp, uint32_t resp_len) {
    if (resp_len < 4) return;
    uint16_t done   = (uint16_t)(resp[1] | ((uint16_t)resp[2] << 8));
    uint8_t  status = resp[3];

    s.transfers += done;
    if ((status & ACK_MASK) != ACK_OK || (status & RESP_PROTOCOL_ERROR)) {
        s.faults++;
        s.last_fault_us = time_us_64();
    } else if (done > 0) {
        s.last_good_us = time_us_64();
    }
    (void)req;
    // A bulk move leaves every AP's address shadow untrustworthy.
    for (int i = 0; i < MAX_APS; i++) s.ap[i].tar_valid = false;
}

void target_status_snoop(const uint8_t *req, const uint8_t *resp, uint32_t resp_len) {
    if (!req || !resp || resp_len == 0) return;

    s.last_traffic_us = time_us_64();

    switch (req[0]) {
        case DAP_TRANSFER:       snoop_transfer(req, resp, resp_len);       break;
        case DAP_TRANSFER_BLOCK: snoop_transfer_block(req, resp, resp_len); break;
        default: break;
        /*
         * Not handled: ID_DAP_ExecuteCommands (0x7F), which packs several
         * commands into one packet. Walking its response needs per-command
         * response lengths. Traffic through it still registers as activity
         * (above), so the worst case is that state stays CONNECTED rather than
         * resolving to running/halted. Revisit if hardware shows OpenOCD
         * routing DHCSR polls through it.
         */
    }
}

void target_status_get(target_status_t *out) {
    if (!out) return;

    uint64_t now = time_us_64();
    bool attached = s.last_traffic_us != 0 &&
                    (now - s.last_traffic_us) < IDLE_TIMEOUT_US;

    const ap_state_t *core0 = NULL;
    for (int i = 0; i < MAX_APS; i++) {
        if (!s.ap[i].in_use || !s.ap[i].dhcsr_seen) continue;
        if (!core0 || s.ap[i].base < core0->base) core0 = &s.ap[i];
    }
    uint32_t dhcsr = core0 ? core0->dhcsr : 0;

    out->dhcsr           = dhcsr;
    out->dpidr           = s.dpidr;
    out->transfers       = s.transfers;
    out->faults          = s.faults;
    out->dhcsr_reads     = s.dhcsr_reads;
    out->last_traffic_us = s.last_traffic_us;
    out->host_attached   = attached;

    if (!attached) {
        out->state = TARGET_IDLE;
        return;
    }
    /*
     * Red means the link is broken RIGHT NOW — not "a transfer failed at some
     * point". Attaching a debugger legitimately produces failed transfers: the
     * dormant-to-SWD wake sequence and the clearing of sticky error bits both
     * come back not-OK, and painting that red made a normal connect look like a
     * hardware fault. So a fault only counts while nothing has succeeded since
     * it — which still catches a truly dead link (a pulled wire keeps failing
     * with no successes to clear it) and ignores the handshake.
     */
    if (s.last_fault_us != 0 && (now - s.last_fault_us) < FAULT_HOLD_US &&
        s.last_fault_us >= s.last_good_us) {
        out->state = TARGET_FAULT;
        return;
    }
    if (s.dhcsr_reads == 0) {
        out->state = TARGET_CONNECTED;
        return;
    }
    if (dhcsr & DHCSR_S_LOCKUP)     out->state = TARGET_FAULT;
    else if (dhcsr & DHCSR_S_HALT)  out->state = (dhcsr & DHCSR_C_STEP)
                                                 ? TARGET_STEPPING : TARGET_HALTED;
    else if (dhcsr & DHCSR_S_SLEEP) out->state = TARGET_SLEEPING;
    else                            out->state = TARGET_RUNNING;
}
