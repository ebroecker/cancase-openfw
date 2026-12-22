/* slcan_example.c, Layer 3: slcan example app (ops 0x33/20/21/22/23/46/47/50) over usb_transport.
 *
 * Der Bootcode-Transport (BC_RECV/BC_SEND/BC_DISPATCH, ctx-Adressen,
 * Framing/Chunking/Drain-Gate) lebt in usb_transport.c/.h — diese Datei
 * enthaelt KEINE direkten Transport-Zugriffe mehr (Umbau, kein Fix: alle
 * Op-Semantiken identisch zum Stand 0177e0dc, Rohdaten
 * phase-D/transport/strict/).
 *
 * Host protocol (used by tools/cancased.py):
 *   packet  = {u16 op, u16 0, u32 plen, payload...}
 *   op 0x33 identity        -> payload = ASCII fw_ident
 *   op 0x20 slcan TX        -> payload = ASCII line ("t100855AA..."),
 *                              reply = 1 B (0 = ok, 1 = busy, 2 = reject)
 *   op 0x23 binary TX       -> payload = 16 B {ext, rtr, dlc, channel,
 *                              u32 id LE, data[8]}, reply wie op 0x20
 *   op 0x21 RX POLL         -> reply = {u8 n, n x 20 B: {u32 ltick, u8 ch,
 *                              u8 ext, u8 rtr, u8 dlc, u32 id, u8 data[8]}}
 *   op 0x22 config          -> a = bitrate, b = bit0 listen-only,
 *                              bit1 busoff-policy (v0.3: 1 = AUTO
 *                              default, 0 = NOTIFY/host-controlled),
 *                              bit2 loopback, bit3 triple-sampling (v0.5),
 *                              optional payload byte 8 = channel (v0.7);
 *                              runs the full proven re-init for that channel
 *   op 0x66 soft reboot     -> WDT off, jump to boot code (no reply)
 */
#include "cancase/usb_backend.h"
#include "cancase/usb_transport.h"
#include "cancase/slcan_example.h"
#include "cancase/diag_legacy.h"
#include "cancase/board_hal.h"

#ifdef CANCASE_EP0_PROBE
#include "cancase/ep0_probe.h"   /* G0'-Liveprobe: NUR im Probe-Build */
#endif

extern const char fw_ident[];
extern hal_status_t hal_init_step(unsigned step);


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

/* Baut genau den produktiven op-0x46-Reply. Der Host-Test ruft diese
 * Funktion mit gemockten SJA-Registern auf, ohne USB-Transport zu benoetigen. */
int slcan_build_diag_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch)
{
    can_status_t s;
    uint8_t rh46, rt46, used46;

    if (!r || cap < SLCAN_DIAG_REPLY_LEN ||
        (ch != CAN_CH0 && ch != CAN_CH1)) return -1;
    can_get_status(ch, &s);            /* zentrale IR-/ECC-/ALC-Dekodierung */
    usb_transport_rxq_state(&rh46, &rt46, &used46);
    usb_transport_reply_hdr(r, 0x46u, 0u, SLCAN_DIAG_PAYLOAD_LEN);

    /* Payload-Layout (Offsets relativ zu r[16]), v0.4: 42 B:
     *  [0] hal_rc  [1] restore_err  [2] can_init_rc  [3] state
     *  [4..7] tx_count  [8..11] rx_count  [12..15] busoff_count
     *  [16] ring h  [17] ring t  [18] ring used
     *  [19..22] last_tx_rc  [23] hal raw  [24] state echo
     *  [25] selftest  [26] TXERR  [27] RXERR
     *  [28] last_ecc  [29] last_alc
     *  [30..33] bus_error_count  [34..37] arb_lost_count
     *  [38..41] overrun_count (alle u32 LE)
     */
    r[16] = (uint8_t)(g_hal_rc == -1000 ? 0x7F : (int8_t)g_hal_rc);
    r[17] = g_restore_err;
    r[18] = (uint8_t)(g_can_init_rc[ch] == -1000 ? 0x7F :
                       (int8_t)g_can_init_rc[ch]);
    r[19] = (uint8_t)s.state;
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

/* Alter Host-/Testaufruf bleibt ausdrücklich CH0. */
int slcan_build_diag_reply(uint8_t *r, uint32_t cap)
{
    return slcan_build_diag_reply_ch(r, cap, CAN_CH0);
}

int slcan_config_channel(const uint8_t *payload, uint32_t pl2)
{
    /* Alte 8-B-Payloads haben kein Kanalbyte und bleiben CH0. */
    if (pl2 < 9u) return CAN_CH0;
    if (!payload || payload[8] > (uint8_t)CAN_CH1) return -1;
    return payload[8];
}

int slcan_diag_channel(const uint8_t *payload, uint32_t pl2)
{
    /* 0x46 ohne optionales Kanalbyte bleibt CH0. */
    if (pl2 < 1u) return CAN_CH0;
    if (!payload || payload[0] > (uint8_t)CAN_CH1) return -1;
    return payload[0];
}

/* ---- pure helpers (host-testable) ---------------------------------------- */
static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* "t12381122334455667788" / "T000001238..." / "r123" / "R00000123"
 * -> can_frame_t. Returns consumed length incl. command char, or -1. */
int slcan_parse_tx(const char *cmd, int len, can_frame_t *f) {
    if (len < 1 || !cmd || !f) return -1;
    int ext = (cmd[0] == 'T' || cmd[0] == 'R');
    int rtr = (cmd[0] == 'r' || cmd[0] == 'R');
    int nid  = ext ? 8 : 3;
    int ndat = ext ? 1 + 8 + 1 : 1 + 3 + 1;   /* cmd + id + dlc */
    if (cmd[0] != 't' && cmd[0] != 'T' && cmd[0] != 'r' && cmd[0] != 'R')
        return -1;
    if (len < ndat) return -1;
    uint32_t id = 0;
    for (int i = 0; i < nid; i++) {
        int v = hexval(cmd[1 + i]);
        if (v < 0) return -1;
        id = (id << 4) | (uint32_t)v;
    }
    if (ext ? (id >> 29) : (id >> 11)) return -1;   /* range check */
    int dlc = hexval(cmd[1 + nid]);
    if (dlc < 0 || dlc > 8) return -1;
    int total = ndat + (rtr ? 0 : 2 * dlc);
    if (len < total) return -1;
    for (int i = 0; i < (rtr ? 0 : dlc); i++) {
        int hi = hexval(cmd[1 + nid + 1 + 2 * i]);
        int lo = hexval(cmd[1 + nid + 2 + 2 * i]);
        if (hi < 0 || lo < 0) return -1;
        f->data[i] = (uint8_t)((hi << 4) | lo);
    }
    f->id = id; f->dlc = (uint8_t)dlc;
    f->extended = (bool)ext; f->rtr = (bool)rtr;
    f->ltick = hal_ltick();
    return total;
}

/* op 0x23: kompaktes Binaerformat, unabhaengig vom ASCII-Parser.
 * Byte 3 ist seit v0.7 der Kanal (0/1); alte Treiber senden dort 0.
 * Die acht Datenbytes werden immer vollstaendig uebernommen; dlc begrenzt
 * spaeter im bewährten Sende-Pfad die tatsaechlich gueltigen Bytes. */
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

int slcan_format_rx(const can_frame_t *f, char *out, int cap) {
    static const char hx[] = "0123456789ABCDEF";
    if (!f || !out || cap < 3) return -1;
    int n = 0;
    if (!f->extended) {
        if (cap < 5 + 1 + 2 * f->dlc + 1) return -1;
        out[n++] = f->rtr ? 'r' : 't';
        out[n++] = hx[(f->id >> 8) & 0xF];
        out[n++] = hx[(f->id >> 4) & 0xF];
        out[n++] = hx[f->id & 0xF];
    } else {
        if (cap < 1 + 8 + 1 + 2 * f->dlc + 1) return -1;
        out[n++] = f->rtr ? 'R' : 'T';
        for (int s = 28; s >= 0; s -= 4) out[n++] = hx[(f->id >> s) & 0xF];
    }
    out[n++] = hx[f->dlc & 0xF];
    if (!f->rtr)
        for (int i = 0; i < f->dlc; i++) {
            out[n++] = hx[f->data[i] >> 4];
            out[n++] = hx[f->data[i] & 0xF];
        }
    out[n++] = '\r';
    return n;
}

/* ---- backend vtable ------------------------------------------------------ */
static int slc_init(void) { usb_transport_rxq_reset(); return 0; }

/* ---- op 0x6D: minimal_tx_6d — ALTER DIAGNOSEPFAD (nicht produktiv). ----
 * Portiert aus fw/main.c minimal_tx() (v0.61..v0.73-Ara). Flags =
 * cmd[12..15] (u32), Reply = 16+400 B (st[]-Layout wie Referenz).
 * WICHTIG (Referenzmatrix-Korrektur):
 *  - NICHT die Referenz fuer den produktiven TX/RX-Pfad. Produktiv-Referenz
 *    ist die PoC detect_harvest()-Familie (op 0x10/memtype 0x6C):
 *    TX = Stage 18 (TXB-Readback, eindeutiger Payload), RX = Stage 19/20
 *    (SJA-Poll RBS, RXB-Fenster, RRB, FIFO/Overrun).
 *  - Die FI/DLC-Behandlung dieses Diagnosepfads (stale TXB-Mirror etc.)
 *    ist keine funktionierende Referenz.
 *  - Die Doorbell-Abbruchbedingung (Abbruch nach dem Doorbell-Fenstercheck
 *    bei totem Fenster) ist NICHT 1:1 zur PoC — dokumentierte Absicht.
 * -------------------------------------------------------------- */
static void slc_poll(void) {
    uint8_t *cmd;
    uint16_t op;

#ifdef CANCASE_EP0_PROBE
    ep0_probe_poll();        /* G0': EP0-Eventwort-Sampling, JEDE Loop-Pass */
#endif
    int plen = usb_transport_poll();     /* Reply-Chunks entleeren VOR dem
                                        naechsten Kommando (bootcode
                                        0x14d30 1:1), dann Kommando holen */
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
        /* v1.08c: Soft-Reboot als ECHTER CPU-Reset über den Watchdog.
         * Der Raw-Jump zu 0x01000000 liess die USB-Session kollabieren
         * (live verifiziert: nach dem Jump bleibt das Gerät enumeriert,
         * aber STUMM — der Bootcode-Re-Entry bedient die Endpoints nicht
         * mehr; der fwloader fällt darauf auf usb_reset, der das Gerät
         * endgültig verliert, 40+ s Enumerations-Chaos). Der WD-Reset
         * kalt-resetet die komplette CPU: Pull-up fällt, saubere
         * Re-Enumeration, Bootcode im definierten Power-up-Zustand. */
        *(volatile uint16_t *)WD_CMR = WD_CMR_OEM;      /* OEM-Timeout      */
        *(volatile uint16_t *)WD_CR  = WD_KEY_RESTART;  /* Zaehler restart  */
        *(volatile uint16_t *)WD_OMR = WD_OMR_ARM_RSTEN;/* arm + reset-on-ovf*/
        for (;;) { }                         /* WD uebernimmt in Sekunden */
    }
    if (op == 0x33u) {                       /* identity */
        uint8_t r[16 + 64];
        uint32_t n = 0;
        while (fw_ident[n] && n < 64u) { r[16 + n] = (uint8_t)fw_ident[n]; n++; }
        usb_transport_reply_hdr(r, op, 0u, n);
        usb_transport_send(r, 16u + n);
        return;
    }
    if (op == 0x20u && pl2 >= 1u && pl2 <= 32u) {    /* slcan TX line */
        /* REPLY-TIMING-TEST (eine Firmware-Variable, 2026-12-18):
         * Reply ZUERST senden, can_send_frame erst DANACH ausfuehren.
         * Hypothese: TXB/CMR-Writes waehrend des USB-Reply-Transfers
         * gehen in der Engine-Bridge verloren. Status = Parse-/Queue-
         * Abnahme; das echte can_send_frame-Result landet in g_last_tx_rc
         * (via 0x46/0x47 last_tx auslesbar). */
        uint8_t r[17];
        can_frame_t f;
        int used = slcan_parse_tx((const char *)(cmd + 8), (int)pl2, &f);
        int rc = (used > 0) ? 0 : -3;
        r[16] = (rc == 0) ? 0u : 2u;
        g_last_tx_rc[CAN_CH0] = rc;
        usb_transport_reply_hdr(r, op, 0u, 1u);
        usb_transport_send(r, 17u);
        if (used > 0) {
            int trc = can_send_frame(CAN_CH0, &f);  /* deferred: nach Reply */
            g_last_tx_rc[CAN_CH0] = trc;
        }
        return;
    }
    if (op == 0x23u) {                       /* binary TX, 16 B payload */
        /* Wie op 0x20: Reply zuerst, echtes TX-Result erst danach in
         * g_last_tx_rc[ch]. Byte 3 der Payload (cmd[11]) ist seit v0.7
         * der Kanal; alte Treiber senden 0. op 0x20 (ASCII) bleibt
         * ausdruecklich CH0-only, beide TX-Ops duerfen gemischt werden. */
        uint8_t r[17];
        can_frame_t f;
        int ch = (pl2 >= 4u && cmd[11] <= (uint8_t)CAN_CH1) ?
                 (int)cmd[11] : -1;
        int used = slcan_parse_bin_tx(cmd + 8, pl2, &f);
        int rc = (used > 0) ? 0 : -3;

        if (ch < 0) {                   /* ungueltiger Kanal: kein CH0-Update */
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
            int trc = can_send_frame((can_channel_t)ch, &f); /* nach Reply */
            g_last_tx_rc[ch] = trc;
        }
        return;
    }
    if (op == 0x21u) {                       /* RX poll: drain ring, 20 B/slot */
        uint8_t recs[USB_TRANSPORT_RXQ_N * USB_TRANSPORT_RXQ_REC];
        uint8_t r[16 + 1 + USB_TRANSPORT_RXQ_N * 20u];
        int n = usb_transport_rxq_drain(recs, USB_TRANSPORT_RXQ_N);
        for (int k = 0; k < n; k++)
            for (int b = 0; b < 20; b++)
                r[16 + 1 + k * 20u + b] = recs[k * 20u + b];
        r[16] = (uint8_t)n;
        usb_transport_reply_hdr(r, op, 0u, 1u + (uint32_t)n * 20u);
        usb_transport_send(r, 16u + 1u + (uint32_t)n * 20u);
        return;
    }
    if (op == 0x22u) {                       /* config: a=bitrate, b=flags, ch */
        uint32_t a = (uint32_t)cmd[8] | ((uint32_t)cmd[9] << 8) |
                     ((uint32_t)cmd[10] << 16) | ((uint32_t)cmd[11] << 24);
        uint32_t b = (uint32_t)cmd[12] | ((uint32_t)cmd[13] << 8) |
                     ((uint32_t)cmd[14] << 16) | ((uint32_t)cmd[15] << 24);
        int ch = slcan_config_channel(cmd + 8, pl2);
        uint8_t r[17];
        can_config_t cfg;
        int init_rc;

        if (ch < 0) {                       /* ungueltiger Kanal: reject */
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
         * (BTR1.SAM, nur bis 500 kbit/s). Das bestehende
         * Command-/Payload-Layout und die Bits 0/1 bleiben unveraendert. */
        /* v0.3 M2: b bit1 = busoff-policy. 1 = AUTO (FW-Default,
         * abwaertskompatibel), 0 = NOTIFY (Host entscheidet per
         * restart_ms / restart; Kernel-Treiber fordert 0 an). */
        /* v0.7: cmd[16] bzw. Payload-Offset 8 waehlt den Kanal. Fehlendes
         * Byte (alte 8-B-Payload) bedeutet CH0; nur dieser Kanal wird
         * re-initialisiert. */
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
        /* Transport-Validierung (Phase D): RAM-only Diagnoseop. KEIN
         * SJA-, Engine-, CAN- oder Watchdog-Zugriff. Die ctx-Felder
         * werden GELESEN bevor der eigene send_reply sie veraendert.
         * Feldbedeutungen erst NACH der Bootcode-Pruefung beschriften:
         *   [0..3]   c = ctx_ptr()
         *   [4..7]   u32 @ c+0x000   (BC_SEND-Limit-Feld!)
         *   [8..11]  u32 @ c+0x004
         *   [12..15] u32 @ c+0x724
         *   [16..19] u32 @ c+0x728
         *   [20..23] u32 @ c+0x72c
         * RAM-only-Status (can_get_status_ram, keine SJA-Reads):
         *   [24]     can state
         *   [25..28] tx_count   [29..32] rx_count   [33..36] busoff_count
         *   [37..40] last_tx_rc (s32)
         *   [41] ring head  [42] tail  [43] used
         * Reply gesamt 16+44 = 60 B < 64. */
        {
            uint8_t r9[16 + 44];
            can_status_t s;
            uint8_t ctxd[24];
            can_get_status_ram(CAN_CH0, &s);
            usb_transport_diag_ctx(ctxd);   /* RAM-only, VOR eigenem Reply */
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
        /* v1.07: synthetic reply-size probe. GESAMTANTWORT = 16+N Byte
         * (16-B-Header + N Nutzdaten), max. 512 B. NO SJA access involved.
         * Verbindliches Protokoll (0x50-Fix, konsistent validiert):
         *   gueltig:   N = 1..496          -> 16+N Byte Nutzdaten-Reply
         *   ungueltig: N = 0 und N > 496
         *              (inkl. N = 513..65535) -> EXPLIZITER 17-B-Reject:
         *              Header-Status 0x03 (Feld [2..3], wie PoC read_hdr)
         *              + Payload 0xEE. KEIN stilles Kuerzen, KEINE Ersetzung
         *              durch N=1, KEIN Timeout.
         *   ungueltige Payload-Laengen (pl2 == 0 oder pl2 > 2) werden
         *   ebenfalls explizit mit 0x03/0xEE abgelehnt.
         * N-Protokoll: pl2 == 1 -> N = cmd[8] (byte-kompatibel)
         *              pl2 == 2 -> N = cmd[8] | cmd[9]<<8 (u16)
         * send_reply-Kapazitaet: 0x724-0x524 = 512 B GESAMT inkl. 16-B-
         * Header, daher N <= 496. */
        uint32_t nn;
        uint8_t rrej[17];
        if (pl2 == 0u || pl2 > 2u) {         /* ungueltige Payload-Laenge */
            usb_transport_reply_hdr(rrej, op, 0u, 1u);
            rrej[2] = 0x03u; rrej[16] = 0xEEu;
            usb_transport_send(rrej, 17u);
            return;
        }
        nn = (pl2 == 2u) ? ((uint32_t)cmd[8] | ((uint32_t)cmd[9] << 8))
                         : (uint32_t)cmd[8];
        if (nn == 0u || nn > 496u) {         /* ungueltiges N: explizit */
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
    if (op == 0x46u) {
        /* v0.7: optionales ein Byte Kanal-Payload (cmd[8]); ohne Byte
         * bleibt die Abfrage CH0. Die 42-B-Antwort und ihr Layout bleiben
         * unveraendert, aber Status und last_tx_rc kommen vom Kanal. */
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
    if (diag_legacy_op(op, cmd))             /* Legacy-Diagnose (0x44/45/52/6D) */
        return;
#ifdef CANCASE_EP0_PROBE
    if (op == 0x53u) {
        /* G0'-Liveprobe (NUR Probe-Build): EP0-Event-Status lesen oder
         * Stage 2 (Mailbox-14-Fetch) scharf schalten. payload[0]:
         *   0 (oder leer) = nur lesen, 1 = Stage 2 aktivieren.
         * Reply = 16 + 80 B, Layout siehe ep0_probe.c. */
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
