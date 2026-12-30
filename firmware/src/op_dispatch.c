/* op_dispatch.c, Layer 3: binary example app (ops 0x33/21/25/23/46/47/50) over usb_transport.
 *
 * The boot code transport (BC_RECV/BC_SEND/BC_DISPATCH, ctx addresses,
 * framing/chunking/drain gate) lives in usb_transport.c/.h — this file
 * contains NO direct transport accesses anymore (refactor, not a fix: all
 * remaining op semantics remain as before; ASCII op 0x20 was completely
 * removed in FW v0.8; raw data in phase-D/transport/strict/).
 *
 * Host protocol (used by tools/cancased.py):
 *   packet  = {u16 op, u16 0, u32 plen, payload...}
 *   op 0x33 identity        -> payload = ASCII fw_ident
 *   op 0x23 binary TX       -> payload = 16 B {ext, rtr, dlc, channel,
 *                              u32 id LE, data[8]}, reply = 1 B Status
 *   op 0x24 counter reset   -> payload = 1 B channel, reply = 1 B rc
 *   op 0x48 TX trace        -> payload = 16 B completion snapshot
 *                              (SR/IR/ECC/TEC before/after/RC), RAM-only
 *   op 0x21 RX POLL (v0.20) -> OUT-Payload {u32 request_id, u32 ack_request_id,
 *                              u8 max_records}; Reply = {u16 0x00A1, u16 errcode,
 *                              u32 request_id, u8 n, n x 20 B Records}.
 *                              Records: {u32 ltick, u8 ch, u8 ext, u8 rtr,
 *                              u8 dlc, u32 id, u8 data[8]}. Peek does not change the
 *                              ring tail; only a matching ACK commits.
 *   op 0x25 config          -> a = bitrate, b = bit0 listen-only,
 *                              bit1 busoff-policy (v0.3: 1 = AUTO
 *                              default, 0 = NOTIFY/host-controlled),
 *                              bit2 loopback, bit3 triple-sampling (v0.5),
 *                              optional payload byte 8 = channel (v0.7);
 *                              runs the full proven re-init for that channel
 *   op 0x66 soft reboot     -> WDT off, jump to boot code (no reply)
 */
#include "cancase/usb_backend.h"
#include "cancase/usb_transport.h"
#include "cancase/op_dispatch.h"
#include "op_dispatch_internal.h"
#include "cancase/diag_legacy.h"
#include "cancase/board_hal.h"

#ifdef CANCASE_EP0_PROBE
#include "ep0_probe.h"          /* G0' live probe: ONLY in the probe build */
#endif

extern const char fw_ident[];


/* Phase B diagnostics (op 0x46, read-only) */
static int      g_hal_rc = -1000;   /* hal_init() rc; -1000 = not run    */
static uint8_t  g_restore_err = 0xFF;
static int      g_can_init_rc[2] = { -1000, -1000 };
static int      g_last_tx_rc[2] = { -1000, -1000 };

void usb_backend_diag_set_init(int hal_rc, uint8_t restore_err) {
    g_hal_rc = hal_rc; g_restore_err = restore_err;
}
void usb_backend_diag_set_can_init(int rc) {
    g_can_init_rc[CAN_CH0] = rc;
}
void usb_backend_diag_set_can_init_ch(can_channel_t ch, int rc) {
    if (ch == CAN_CH0 || ch == CAN_CH1)
        g_can_init_rc[ch] = rc;
}

static void slcan_put_le32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint32_t slcan_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Builds exactly the production op 0x46 reply. The host test calls this
 * function with mocked SJA registers, without needing USB transport. */
int slcan_build_diag_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch)
{
    can_status_t s;
    uint8_t rh46, rt46, used46;

    if (!r || cap < SLCAN_DIAG_REPLY_LEN ||
        (ch != CAN_CH0 && ch != CAN_CH1)) return -1;
    can_get_status(ch, &s);            /* central IR/ECC/ALC decoding */
    usb_transport_rxq_state(&rh46, &rt46, &used46);
    usb_transport_reply_hdr(r, 0x46u, 0u, SLCAN_DIAG_PAYLOAD_LEN);

    /* Payload layout (offsets relative to r[16]), v0.4: 42 B:
     *  [0] hal_rc  [1] restore_err  [2] can_init_rc  [3] CAN err state
     *  [4..7] tx_count  [8..11] rx_count  [12..15] busoff_count
     *  [16] ring h  [17] ring t  [18] ring used
     *  [19..22] last_tx_rc  [23] hal raw  [24] lifecycle state echo
     *  [25] selftest  [26] TXERR  [27] RXERR
     *  [28] last_ecc  [29] last_alc
     *  [30..33] bus_error_count  [34..37] arb_lost_count
     *  [38..41] overrun_count (all u32 LE)
     */
    r[16] = (uint8_t)(g_hal_rc == -1000 ? 0x7F : (int8_t)g_hal_rc);
    r[17] = g_restore_err;
    r[18] = (uint8_t)(g_can_init_rc[ch] == -1000 ? 0x7F :
                       (int8_t)g_can_init_rc[ch]);
    r[19] = (uint8_t)s.err;             /* ACTIVE/PASSIVE/BUSOFF, not lifecycle */
    slcan_put_le32(&r[20], s.tx_count);
    slcan_put_le32(&r[24], s.rx_count);
    slcan_put_le32(&r[28], s.busoff_count);
    r[32] = rh46; r[33] = rt46; r[34] = used46;
    slcan_put_le32(&r[35], (uint32_t)g_last_tx_rc[ch]);
    r[39] = (uint8_t)(g_hal_rc == -1000 ? 0xFFu : (uint8_t)g_hal_rc);
    r[40] = (uint8_t)s.state;
#ifdef CANCASE_NO_SELFTEST
    r[41] = 1u;
#else
    r[41] = 0u;
#endif
    r[42] = s.txerr;
    r[43] = s.rxerr;
    r[44] = s.last_ecc;
    r[45] = s.last_alc;
    slcan_put_le32(&r[46], s.bus_error_count);
    slcan_put_le32(&r[50], s.arb_lost_count);
    slcan_put_le32(&r[54], s.overrun_count);
    return (int)SLCAN_DIAG_REPLY_LEN;
}

/* The old host/test call still explicitly uses CH0. */
int slcan_build_diag_reply(uint8_t *r, uint32_t cap)
{
    return slcan_build_diag_reply_ch(r, cap, CAN_CH0);
}

int slcan_build_tx_trace_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch)
{
    can_tx_trace_t t;

    if (!r || cap < SLCAN_TX_TRACE_REPLY_LEN ||
        (ch != CAN_CH0 && ch != CAN_CH1)) return -1;
    can_get_tx_trace(ch, &t);           /* RAM-only, no IR read */
    usb_transport_reply_hdr(r, 0x48u, 0u, SLCAN_TX_TRACE_PAYLOAD_LEN);

    /* Payload layout, all offsets relative to r[16]:
     * [0..3] sequence u32 LE  [4] SR  [5] IR  [6] ECC  [7] CAN err
     * [8] TEC before CMR  [9] TEC after completion  [10] RXERR after completion
     * [11] rc s8  [12] polls  [13] valid  [14..15] reserved (0). */
    slcan_put_le32(&r[16], t.sequence);
    r[20] = t.sr;
    r[21] = t.ir;
    r[22] = t.ecc;
    r[23] = t.err;
    r[24] = t.tec_before;
    r[25] = t.tec_after;
    r[26] = t.rxerr_after;
    r[27] = (uint8_t)t.rc;
    r[28] = t.polls;
    r[29] = t.valid;
    r[30] = 0u;
    r[31] = 0u;
    return (int)SLCAN_TX_TRACE_REPLY_LEN;
}

int slcan_config_channel(const uint8_t *payload, uint32_t pl2)
{
    /* Old 8-B payloads have no channel byte and remain CH0. */
    if (pl2 < 9u) return CAN_CH0;
    if (!payload || payload[8] > (uint8_t)CAN_CH1) return -1;
    return payload[8];
}

int slcan_diag_channel(const uint8_t *payload, uint32_t pl2)
{
    /* 0x46/0x48 without an optional channel byte remain CH0. */
    if (pl2 < 1u) return CAN_CH0;
    if (!payload || payload[0] > (uint8_t)CAN_CH1) return -1;
    return payload[0];
}

/* ---- pure helpers (host-testable) ---------------------------------------- */
/* op 0x23: compact binary format. Byte 3 has been the channel since v0.7 (0/1);
 * old drivers send 0 there.
 * All eight data bytes are always copied; dlc later limits
 * the actually valid bytes in the proven transmit path. */
int slcan_parse_bin_tx(const uint8_t *payload, uint32_t pl2, can_frame_t *f)
{
    uint32_t id;

    if (!payload || !f || pl2 < SLCAN_BIN_TX_PAYLOAD_LEN)
        return -3;
    if (payload[0] > 1u || payload[1] > 1u ||
        payload[3] > (uint8_t)CAN_CH1 || payload[2] > 8u)
        return -3;

    id = (uint32_t)payload[4] | ((uint32_t)payload[5] << 8) |
         ((uint32_t)payload[6] << 16) | ((uint32_t)payload[7] << 24);
    if ((!payload[0] && id > 0x7FFu) ||
        (payload[0] && id > 0x1FFFFFFFu))
        return -3;

    f->extended = payload[0] != 0u;
    f->rtr = payload[1] != 0u;
    f->dlc = payload[2];
    f->id = id;
    for (int i = 0; i < 8; i++)
        f->data[i] = payload[8 + i];
    f->ltick = hal_ltick();
    return (int)SLCAN_BIN_TX_PAYLOAD_LEN;
}

/* ---- backend vtable ------------------------------------------------------ */
/* ONE staging slot for OP 0x21. The records are copies; the ring tail
 * remains unchanged until the matching ACK. On re-emission with a new
 * request_id, only the staging ID is updated, never the content. */
static uint8_t s_op21_records[SLCAN_OP21_MAX_RECORDS * USB_TRANSPORT_RXQ_REC];
static uint8_t s_op21_staged_n;
static uint32_t s_op21_staging_id;
static bool s_op21_staged;

static int slc_init(void) {
    usb_transport_rxq_reset();
    s_op21_staged_n = 0u;
    s_op21_staging_id = 0u;
    s_op21_staged = false;
    return 0;
}

/* ---- op 0x6D: minimal_tx_6d — OLD DIAGNOSTIC PATH (not production). ----
 * Ported from fw/main.c minimal_tx() (v0.61..v0.73 era). Flags =
 * cmd[12..15] (u32), reply = 16+400 B (st[] layout as in the reference).
 * IMPORTANT (reference matrix correction):
 *  - NOT the reference for the production TX/RX path. The production reference
 *    is the PoC detect_harvest() family (op 0x10/memtype 0x6C):
 *    TX = Stage 18 (TXB readback, unique payload), RX = Stage 19/20
 *    (SJA poll RBS, RXB window, RRB, FIFO/overrun).
 *  - The FI/DLC handling of this diagnostic path (stale TXB mirror etc.)
 *    is not a working reference.
 *  - The doorbell abort condition (abort after the doorbell window check
 *    with a dead window) is NOT 1:1 with the PoC — documented intent.
 * -------------------------------------------------------------- */
static void slc_poll(void) {
    uint8_t *cmd;
    uint16_t op;

#ifdef CANCASE_EP0_PROBE
    ep0_probe_poll();        /* G0': EP0 event word sampling, EVERY loop pass */
#endif
    int plen = usb_transport_poll();     /* Drain reply chunks BEFORE the
                                        next command (boot code
                                        0x14d30 1:1), then fetch the command */
    if (plen == 0)
        return;
    cmd = (uint8_t *)(uintptr_t)usb_transport_cmd();
    op = (uint16_t)(cmd[0] | (cmd[1] << 8));
    uint32_t pl2 = (uint32_t)cmd[4] | ((uint32_t)cmd[5] << 8) |
                   ((uint32_t)cmd[6] << 16) | ((uint32_t)cmd[7] << 24);

    if (op == 0x66u ||                       /* direct soft reboot          */
        (op == 0x10u && cmd[4] == 0x66u)) {  /* v0.34 loader encoding: op 0x10,
                                              * first u32 field = 0x66. The
                                              * fwloader sends this BEFORE every
                                              * download; missing it forced the
                                              * raw USB-port-reset over our
                                              * RUNNING fw (the engine-wedge
                                              * behind every stochastic death) */
        /* v1.08c: soft reboot as a REAL CPU reset via the watchdog.
         * The raw jump to 0x01000000 caused the USB session to collapse
         * (verified live: after the jump the device remains enumerated,
         * but SILENT — boot code re-entry no longer services the endpoints;
         * the fwloader falls back to usb_reset, which
         * permanently loses the device, 40+ s of enumeration chaos). The WD reset
         * cold-resets the entire CPU: pull-up drops, clean
         * re-enumeration, boot code in the defined power-up state. */
        *(volatile uint16_t *)WD_CMR = WD_CMR_OEM;      /* OEM-Timeout      */
        *(volatile uint16_t *)WD_CR  = WD_KEY_RESTART;  /* counter restart  */
        *(volatile uint16_t *)WD_OMR = WD_OMR_ARM_RSTEN;/* arm + reset-on-ovf*/
        for (;;) { }                         /* WD takes over within seconds */
    }
    if (op == 0x33u) {                       /* identity */
        uint8_t r[16 + 64];
        uint32_t n = 0;
        while (fw_ident[n] && n < 64u) { r[16 + n] = (uint8_t)fw_ident[n]; n++; }
        usb_transport_reply_hdr(r, op, 0u, n);
        usb_transport_send(r, 16u + n);
        return;
    }
    if (op == 0x23u) {                       /* binary TX, 16 B payload */
        /* Send reply FIRST, execute can_send_frame only AFTERWARDS:
         * TXB/CMR writes during the USB reply transfer can be lost in the
         * engine bridge. Status = parse acceptance; the actual
         * TX result lands afterwards in g_last_tx_rc[ch] (via 0x46/0x47).
         * The 17-B reply is submitted by the unchanged, proven transport as
         * one chunk; no transport refactor in this fix.
         * Byte 3 of the payload (cmd[11]) selects the channel (0/1). */
        uint8_t r[17];
        can_frame_t f;
        int ch = (pl2 >= 4u && cmd[11] <= (uint8_t)CAN_CH1) ?
                 (int)cmd[11] : -1;
        int used = slcan_parse_bin_tx(cmd + 8, pl2, &f);
        int rc = (used > 0) ? 0 : -3;

        if (ch < 0) {                   /* invalid channel: no CH0 update */
            r[16] = 2u;
            usb_transport_reply_hdr(r, op, 0u, 1u);
            usb_transport_send(r, 17u);
            return;
        }
        r[16] = (rc == 0) ? 0u : 2u;
        g_last_tx_rc[ch] = rc;
        usb_transport_reply_hdr(r, op, 0u, 1u);
        usb_transport_send(r, 17u);
        if (used > 0) {
            int trc = can_send_frame((can_channel_t)ch, &f); /* after reply */
            g_last_tx_rc[ch] = trc;
        }
        return;
    }
    if (op == 0x24u) {                       /* TEC/REC reset, 1 B channel */
        uint8_t r[17];
        int ch = (pl2 == 1u && cmd[8] <= (uint8_t)CAN_CH1) ?
                 (int)cmd[8] : -1;
        int rc;

        if (ch < 0) {                   /* payload/channel invalid */
            r[16] = 2u;
            usb_transport_reply_hdr(r, op, 0u, 1u);
            usb_transport_send(r, 17u);
            return;
        }
        rc = can_clear_error_counters((can_channel_t)ch);
        r[16] = (rc == 0) ? 0u : 1u;
        usb_transport_reply_hdr(r, op, 0u, 1u);
        usb_transport_send(r, 17u);
        return;
    }
    if (op == 0x21u) {                       /* RX Peek+ACK, 20 B/Record */
        uint8_t r[SLCAN_OP21_REPLY_MAX];
        uint32_t request_id = 0u, ack_request_id = 0u;
        uint8_t max_records = 0u, errcode = 0u;
        int n = 0;

        /* According to the boot code disassembly, BC_RECV reports only 1=command-ready,
         * not the total command length. Therefore do not check plen here against
         * 8+payload; pl2 validates the OP21 payload as with the
         * other op handlers. */
        if (pl2 == SLCAN_OP21_CMD_PAYLOAD_LEN) {
            request_id = slcan_get_le32(cmd + 8);
            ack_request_id = slcan_get_le32(cmd + 12);
            max_records = cmd[16];
            /* request_id=0 is reserved: ack==0 means "no ACK",
             * a stage with ID 0 could otherwise never be committed. */
            if (request_id == 0u || max_records > SLCAN_OP21_MAX_RECORDS)
                errcode = 2u;
        } else {
            errcode = 2u;
        }

        if (errcode == 0u) {
            /* ACK first: exactly one commit of the previously staged block.
             * ack==0 or a different ID is explicitly not an ACK. */
            if (s_op21_staged && ack_request_id != 0u &&
                ack_request_id == s_op21_staging_id) {
                usb_transport_rxq_commit(s_op21_staged_n);
                s_op21_staged = false;
                s_op21_staged_n = 0u;
            }

            if (s_op21_staged) {
                /* Reply loss/OUT retry: send identical records again.
                 * max_records is not reapplied before the ACK. */
                n = s_op21_staged_n;
                s_op21_staging_id = request_id;
            } else {
                /* Peek copies from the tail but changes neither head nor
                 * tail. An empty ring responds immediately with n=0. */
                n = usb_transport_rxq_peek(s_op21_records, max_records);
                if (n > 0) {
                    s_op21_staged_n = (uint8_t)n;
                    s_op21_staged = true;
                    s_op21_staging_id = request_id;
                }
            }
        }

        r[0] = (uint8_t)(op | 0x80u);
        r[1] = (uint8_t)((op | 0x80u) >> 8);
        r[2] = errcode; r[3] = 0u;
        slcan_put_le32(r + 4, request_id);
        r[8] = (uint8_t)n;
        for (int k = 0; k < n; k++)
            for (unsigned b = 0; b < USB_TRANSPORT_RXQ_REC; b++)
                r[SLCAN_OP21_REPLY_HDR_LEN + k * USB_TRANSPORT_RXQ_REC + b] =
                    s_op21_records[k * USB_TRANSPORT_RXQ_REC + b];
        usb_transport_send(r, SLCAN_OP21_REPLY_HDR_LEN +
                              (uint32_t)n * USB_TRANSPORT_RXQ_REC);
        return;
    }
    /* 0x22 is reserved and must not be used as a host command
     * Configuration is therefore on 0x25. */
    if (op == 0x25u) {                       /* config: a=bitrate, b=flags, ch */
        uint32_t a = (uint32_t)cmd[8] | ((uint32_t)cmd[9] << 8) |
                     ((uint32_t)cmd[10] << 16) | ((uint32_t)cmd[11] << 24);
        uint32_t b = (uint32_t)cmd[12] | ((uint32_t)cmd[13] << 8) |
                     ((uint32_t)cmd[14] << 16) | ((uint32_t)cmd[15] << 24);
        int ch = slcan_config_channel(cmd + 8, pl2);
        uint8_t r[17];
        can_config_t cfg;
        int init_rc;

        if (ch < 0) {                       /* invalid channel: reject */
            r[16] = 2u;
            usb_transport_reply_hdr(r, op, 0u, 1u);
            usb_transport_send(r, 17u);
            return;
        }
        cfg.bitrate = a ? a : 500000u;
        cfg.acceptance_mask = 0xFFFFFFFFu;
        cfg.listen_only = (b & 1u) != 0u;
        cfg.loopback = (b & 4u) != 0u;
        cfg.triple_sampling = (b & 8u) != 0u;
        cfg.use_raw_btr = false; cfg.btr0 = cfg.btr1 = 0;
        /* v0.5: bit2 = loopback (STM + SRR), bit3 = triple-sampling
         * (BTR1.SAM, only up to 500 kbit/s). The existing
         * command/payload layout and bits 0/1 remain unchanged. */
        /* v0.3 M2: b bit1 = busoff-policy. 1 = AUTO (FW-Default,
         * backwards-compatible), 0 = NOTIFY (host decides via
         * restart_ms / restart; kernel driver requests 0). */
        /* v0.7: cmd[16] or payload offset 8 selects the channel. A missing
         * byte (old 8-B payload) means CH0; only this channel is
         * reinitialized. */
        init_rc = can_init_channel((can_channel_t)ch, &cfg);
        g_can_init_rc[ch] = init_rc;
        r[16] = (init_rc == 0) ? 0u : 1u;
        can_busoff_set_policy((can_channel_t)ch,
                              (b & 2u) ? CAN_BUSOFF_AUTO
                                       : CAN_BUSOFF_NOTIFY);
        usb_transport_reply_hdr(r, op, 0u, 1u);
        usb_transport_send(r, 17u);
        return;
    }
    if (op == 0x47u) {
        /* Transport validation (Phase D): RAM-only diagnostic op. NO
         * SJA, engine, CAN, or watchdog access. The ctx fields
         * are READ before our own send_reply changes them.
         * Label field meanings only AFTER the boot code check:
         *   [0..3]   c = ctx_ptr()
         *   [4..7]   u32 @ c+0x000   (BC_SEND limit field!)
         *   [8..11]  u32 @ c+0x004
         *   [12..15] u32 @ c+0x724
         *   [16..19] u32 @ c+0x728
         *   [20..23] u32 @ c+0x72c
         * RAM-only status (can_get_status_ram, no SJA reads):
         *   [24]     can state
         *   [25..28] tx_count   [29..32] rx_count   [33..36] busoff_count
         *   [37..40] last_tx_rc (s32)
         *   [41] ring head  [42] tail  [43] used
         * Total reply 16+44 = 60 B < 64. */
        {
            uint8_t r9[16 + 44];
            can_status_t s;
            uint8_t ctxd[24];
            can_get_status_ram(CAN_CH0, &s);
            usb_transport_diag_ctx(ctxd);   /* RAM-only, BEFORE our own reply */
            for (int k = 0; k < 24; k++) r9[16 + k] = ctxd[k];
            usb_transport_rxq_state(&r9[57], &r9[58], &r9[59]);
            r9[40] = (uint8_t)s.state;
            r9[41] = (uint8_t)(s.tx_count); r9[42] = (uint8_t)(s.tx_count >> 8);
            r9[43] = (uint8_t)(s.tx_count >> 16); r9[44] = (uint8_t)(s.tx_count >> 24);
            r9[45] = (uint8_t)(s.rx_count); r9[46] = (uint8_t)(s.rx_count >> 8);
            r9[47] = (uint8_t)(s.rx_count >> 16); r9[48] = (uint8_t)(s.rx_count >> 24);
            r9[49] = (uint8_t)(s.busoff_count); r9[50] = (uint8_t)(s.busoff_count >> 8);
            r9[51] = (uint8_t)(s.busoff_count >> 16); r9[52] = (uint8_t)(s.busoff_count >> 24);
            r9[53] = (uint8_t)(g_last_tx_rc[CAN_CH0]);
            r9[54] = (uint8_t)(g_last_tx_rc[CAN_CH0] >> 8);
            r9[55] = (uint8_t)(g_last_tx_rc[CAN_CH0] >> 16);
            r9[56] = (uint8_t)(g_last_tx_rc[CAN_CH0] >> 24);
            usb_transport_reply_hdr(r9, op, 0u, 44u);
            usb_transport_send(r9, 16u + 44u);
        }
        return;
    }
    if (op == 0x50u) {
        /* v1.07: synthetic reply-size probe. TOTAL RESPONSE = 16+N bytes
         * (16-B header + N payload), max. 512 B. NO SJA access involved.
         * Binding protocol (0x50 fix, consistently validated):
         *   valid:     N = 1..496          -> 16+N-byte total reply
         *   invalid:   N = 0 and N > 496
         *              (incl. N = 513..65535) -> EXPLICIT 17-B reject:
         *              header status 0x03 (field [2..3], as in PoC read_hdr)
         *              + payload 0xEE. NO silent truncation, NO replacement
         *              with N=1, NO timeout.
         *   invalid payload lengths (pl2 == 0 or pl2 > 2) are
         *   likewise explicitly rejected with 0x03/0xEE.
         * N protocol: pl2 == 1 -> N = cmd[8] (byte-compatible)
         *              pl2 == 2 -> N = cmd[8] | cmd[9]<<8 (u16)
         * send_reply capacity: 0x724-0x524 = 512 B TOTAL incl. 16-B-
         * header, therefore N <= 496. */
        uint32_t nn;
        uint8_t rrej[17];
        if (pl2 == 0u || pl2 > 2u) {         /* invalid payload length */
            usb_transport_reply_hdr(rrej, op, 0u, 1u);
            rrej[2] = 0x03u; rrej[16] = 0xEEu;
            usb_transport_send(rrej, 17u);
            return;
        }
        nn = (pl2 == 2u) ? ((uint32_t)cmd[8] | ((uint32_t)cmd[9] << 8))
                         : (uint32_t)cmd[8];
        if (nn == 0u || nn > 496u) {         /* invalid N: explicit */
            usb_transport_reply_hdr(rrej, op, 0u, 1u);
            rrej[2] = 0x03u; rrej[16] = 0xEEu;
            usb_transport_send(rrej, 17u);
            return;
        }
        {
            uint8_t r[16 + 496];
            uint32_t i;
            for (i = 0; i < nn; i++) r[16 + i] = (uint8_t)i;
            usb_transport_reply_hdr(r, op, 0u, nn);
            usb_transport_send(r, 16u + nn);
        }
        return;
    }
    if (op == 0x48u) {
        /* Latest TX completion snapshot; optionally one channel byte as with 0x46.
         * The query is RAM-only and in particular does not trigger an IR read. */
        int ch = slcan_diag_channel(cmd + 8, pl2);
        uint8_t r8[SLCAN_TX_TRACE_REPLY_LEN];
        int len;

        if (ch < 0) {
            r8[16] = 2u;
            usb_transport_reply_hdr(r8, op, 0u, 1u);
            usb_transport_send(r8, 17u);
            return;
        }
        len = slcan_build_tx_trace_reply_ch(r8, sizeof r8, (can_channel_t)ch);
        if (len > 0)
            usb_transport_send(r8, (uint32_t)len);
        return;
    }
    if (op == 0x46u) {
        /* v0.7: optional one-byte channel payload (cmd[8]); without a byte
         * the query remains CH0. The 42-B response remains unchanged;
         * p[3] now reports the CAN error state, p[24] the lifecycle. */
        int ch = slcan_diag_channel(cmd + 8, pl2);
        uint8_t r7[SLCAN_DIAG_REPLY_LEN];
        int len;

        if (ch < 0) {
            r7[16] = 2u;
            usb_transport_reply_hdr(r7, op, 0u, 1u);
            usb_transport_send(r7, 17u);
            return;
        }
        len = slcan_build_diag_reply_ch(r7, sizeof r7, (can_channel_t)ch);
        if (len > 0)
            usb_transport_send(r7, (uint32_t)len);
        return;
    }
    if (diag_legacy_op(op, cmd))             /* legacy diagnostics (0x44/45/52/6D) */
        return;
#ifdef CANCASE_EP0_PROBE
    if (op == 0x53u) {
        /* G0' live probe (ONLY in the probe build): read EP0 event status or
         * activate stage 2 (mailbox 14 fetch). payload[0]:
         *   0 (or empty) = read only, 1 = activate stage 2.
         * Reply = 16 + 80 B, layout: see ep0_probe.c. */
        {
            uint8_t mode = (pl2 >= 1u) ? cmd[8] : 0u;
            const uint8_t *p53 = ep0_probe_op53(mode);
            uint8_t r53[16 + 80];
            uint32_t q;
            for (q = 0; q < 80u; q++) r53[16 + q] = p53[q];
            usb_transport_reply_hdr(r53, op, 0u, 80u);
            usb_transport_send(r53, 16u + 80u);
        }
        return;
    }
#endif
    usb_transport_dispatch_default(cmd);     /* boot code handles the rest */
}

static void slc_on_rx(can_channel_t ch, const can_frame_t *f) {
    uint8_t rec[USB_TRANSPORT_RXQ_REC];
    if (ch != CAN_CH0 && ch != CAN_CH1) return;
    rec[0] = (uint8_t)f->ltick; rec[1] = (uint8_t)(f->ltick >> 8);
    rec[2] = (uint8_t)(f->ltick >> 16); rec[3] = (uint8_t)(f->ltick >> 24);
    rec[4] = (uint8_t)ch;
    rec[5] = f->extended ? 1u : 0u; rec[6] = f->rtr ? 1u : 0u;
    rec[7] = f->dlc;
    rec[8] = (uint8_t)f->id; rec[9] = (uint8_t)(f->id >> 8);
    rec[10] = (uint8_t)(f->id >> 16); rec[11] = (uint8_t)(f->id >> 24);
    for (int i = 0; i < 8; i++) rec[12 + i] = f->data[i];
    usb_transport_rxq_push(rec);              /* overwrite oldest on full */
}

static void slc_on_status(can_channel_t ch, const can_status_t *s) {
    (void)ch; (void)s;
}
static void slc_deinit(void) {}

const usb_backend_t usb_backend_slcan = {
    .name = "slcan",
    .init = slc_init, .poll = slc_poll,
    .on_rx = slc_on_rx, .on_status = slc_on_status,
    .deinit = slc_deinit,
};
