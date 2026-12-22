/* usb_transport.c, Layer 1: bootcode USB transport (device side).
 *
 * 1:1 aus usb_backend_slcan.c (Stand 0177e0dc) uebernommen — KEIN
 * Verhaltensfix. Alle Adressen, Kapazitaeten, der Chunk-Drain und die
 * Drain-Gate-Pause sind unveraendert (Rohdaten: phase-D/transport/strict/).
 */
#include "cancase/usb_transport.h"

/* ---- bootcode transport primitives (proven addresses) ------------------- */
#define BC_RECV     ((int (*)(uint32_t *))0x0101491Cu)
#define BC_DISPATCH ((void (*)(void *))0x010101E0u)
#define BC_SEND     ((void (*)(void))0x010146D8u)
#define DEV_SLOT    0x0000A380u
#define CTX_OFF     0x48u

static uint32_t ctx_ptr(void) {
    return *(volatile uint32_t *)DEV_SLOT + CTX_OFF;
}

void usb_transport_send(const uint8_t *data, const uint32_t len) {
    uint32_t c = ctx_ptr();
    volatile uint32_t *off_p = (volatile uint32_t *)(uintptr_t)(c + 0x724);
    volatile uint32_t *pen_p = (volatile uint32_t *)(uintptr_t)(c + 0x728);
    volatile uint32_t *act_p = (volatile uint32_t *)(uintptr_t)(c + 0x72c);
    uint8_t *buf = (uint8_t *)(uintptr_t)(c + 0x524);
    /* Transport-Validierung (Phase D, run_A/run_B/verify + bc_main.dis):
     * BC_SEND (0x010146D8) sendet PRO Aufruf genau EINEN Chunk
     *   chunk = min([ctx+0x728] pending, [ctx+0x00] limit (=0x40, live))
     * von 0x524+ctx+[ctx+0x724] in die FPGA-FIFO und setzt [ctx+0x72c]=1.
     * Der BOOTCODE entlaedt die Folge-Chunks in seiner Main-Loop (0x14d30):
     *   if (0x72c==1) { if (0x728!=0) BC_SEND(); else 0x72c=0; }
     * Back-to-back-BC_SENDs aus einem tight Loop ueberlaufen die FPGA-FIFO
     * (128 B = 2 USB-Pakete tief, gemessen: N=200 -> nur 128 B kamen an).
     * Deshalb 1:1 wie der Bootcode: HIER erster Chunk + Queue aufsetzen,
     * usb_transport_poll() entlaedt den Rest im Main-Loop-Rhythmus.
     * Kapazitaet 0x724-0x524 = 512 B (max. Reply 416). */
    if (len == 0u || len > 0x200u) return;
    if (*act_p != 0u && *pen_p != 0u) return;   /* Vorheriger Reply laeuft
                                        noch: verwerfen (kann in unserem
                                        single-threaded Op-Handler nicht
                                        vorkommen; defensiv) */
    for (uint32_t i = 0; i < len; i++)
        buf[i] = data[i];
    *off_p = 0u;
    *pen_p = len;
    BC_SEND();                           /* erster Chunk geht sofort raus */
}

/* bootcode 0x14d30 1:1: Service-Routine zum Entleeren der Reply-Chunks.
 * Wird von usb_transport_poll() am Anfang aufgerufen (vor BC_RECV). */
static void usb_send_service(void) {
    uint32_t c = ctx_ptr();
    volatile uint32_t *off_p = (volatile uint32_t *)(uintptr_t)(c + 0x724);
    volatile uint32_t *pen_p = (volatile uint32_t *)(uintptr_t)(c + 0x728);
    volatile uint32_t *act_p = (volatile uint32_t *)(uintptr_t)(c + 0x72c);
    if (*act_p != 1u) return;
    if (*pen_p != 0u) {
        /* Drain-Gate (live belegt, regression_0x50.log Lauf 3): pushen wir
         * Chunks schneller, als die FPGA-FIFO entleert, kommt der USB-Stream
         * um die Stale-Reste des Vorgaenger-Transfers VERSCHOBEN an
         * (Prefix-Garbage 81 81/aa aa/76 76, Reply-Ende 2 B hinten nach).
         * 64 B = 43 us @ USB fullspeed; konservative ~0.3 ms Pause zwischen
         * den Pushs (Bootcode-Main-Loop-Takt war aehnlich langsam). */
        volatile uint32_t n = 2000u;
        while (n--) { }
        BC_SEND();                       /* naechster Chunk */
    } else {
        *act_p = 0u;                     /* Reply vollstaendig zugestellt */
    }
}

void usb_transport_reply_hdr(uint8_t *r, uint32_t op, uint32_t addr,
                             uint32_t len) {
    for (int i = 0; i < 16; i++) r[i] = 0;
    r[0] = 0x90;
    r[4] = (uint8_t)op; r[5] = (uint8_t)(op >> 8);
    r[8] = (uint8_t)addr; r[9] = (uint8_t)(addr >> 8);
    r[10] = (uint8_t)(addr >> 16); r[11] = (uint8_t)(addr >> 24);
    r[12] = (uint8_t)len; r[13] = (uint8_t)(len >> 8);
    r[14] = (uint8_t)(len >> 16); r[15] = (uint8_t)(len >> 24);
}

/* ---- RX record ring (callback pushes, op handler drains) ----------------- */
static uint8_t s_rxq[USB_TRANSPORT_RXQ_N][USB_TRANSPORT_RXQ_REC];
static volatile uint8_t s_rh, s_rt;             /* head/tail */

void usb_transport_rxq_push(const uint8_t *rec) {
    uint8_t *s = s_rxq[s_rh];
    for (unsigned i = 0; i < USB_TRANSPORT_RXQ_REC; i++) s[i] = rec[i];
    s_rh = (uint8_t)((s_rh + 1u) % USB_TRANSPORT_RXQ_N);   /* overwrite oldest */
    if (s_rh == s_rt)
        s_rt = (uint8_t)((s_rt + 1u) % USB_TRANSPORT_RXQ_N);
}

int usb_transport_rxq_drain(uint8_t *out, int max_rec) {
    int n = 0;
    while (s_rt != s_rh && n < max_rec) {
        const uint8_t *s = s_rxq[s_rt];
        uint8_t *d = out + (uint32_t)n * USB_TRANSPORT_RXQ_REC;
        for (unsigned i = 0; i < USB_TRANSPORT_RXQ_REC; i++) d[i] = s[i];
        n++;
        s_rt = (uint8_t)((s_rt + 1u) % USB_TRANSPORT_RXQ_N);
    }
    return n;
}

void usb_transport_rxq_reset(void) { s_rh = s_rt = 0; }

void usb_transport_rxq_state(uint8_t *head, uint8_t *tail, uint8_t *used) {
    *head = s_rh; *tail = s_rt;
    *used = (uint8_t)((uint8_t)(s_rh - s_rt) % USB_TRANSPORT_RXQ_N);
}

/* ---- command fetch -------------------------------------------------------- */
/* Regressionstest 2026-12-18: s_cmd-Kopieschicht zurueckgenommen.
 * usb_transport_cmd() zeigt wieder direkt auf ctx + 0x24 (alter Direktpfad).
 * Keine USB-, CAN-, Timer- oder Op-Handler-Aenderungen. */
static int     s_cmd_len;

int usb_transport_poll(void) {
    uint32_t plen = 0;
    usb_send_service();                  /* bootcode 0x14d30 1:1: pending
                                        Reply-Chunks entleeren VOR dem
                                        naechsten Kommando */
    s_cmd_len = 0;
    if (BC_RECV(&plen) != 0 || plen == 0)
        return 0;
    if (plen > USB_TRANSPORT_CMD_MAX) plen = USB_TRANSPORT_CMD_MAX;
    s_cmd_len = (int)plen;
    return s_cmd_len;
}

int usb_transport_receive(uint8_t *buf, int cap) {
    if (!buf || s_cmd_len == 0 || cap < s_cmd_len) return -1;
    const uint8_t *cmd = (const uint8_t *)(uintptr_t)(ctx_ptr() + 0x24);
    for (int i = 0; i < s_cmd_len; i++) buf[i] = cmd[i];
    return s_cmd_len;
}

const uint8_t *usb_transport_cmd(void) {
    return (const uint8_t *)(uintptr_t)(ctx_ptr() + 0x24);
}

void usb_transport_diag_ctx(uint8_t out[24]) {
    uint32_t c = ctx_ptr();
    uint32_t f000 = *(volatile uint32_t *)(uintptr_t)(c + 0x00);
    uint32_t f004 = *(volatile uint32_t *)(uintptr_t)(c + 0x04);
    uint32_t f724 = *(volatile uint32_t *)(uintptr_t)(c + 0x724);
    uint32_t f728 = *(volatile uint32_t *)(uintptr_t)(c + 0x728);
    uint32_t f72c = *(volatile uint32_t *)(uintptr_t)(c + 0x72c);
    out[0] = (uint8_t)c; out[1] = (uint8_t)(c >> 8);
    out[2] = (uint8_t)(c >> 16); out[3] = (uint8_t)(c >> 24);
    out[4] = (uint8_t)f000; out[5] = (uint8_t)(f000 >> 8);
    out[6] = (uint8_t)(f000 >> 16); out[7] = (uint8_t)(f000 >> 24);
    out[8] = (uint8_t)f004; out[9] = (uint8_t)(f004 >> 8);
    out[10] = (uint8_t)(f004 >> 16); out[11] = (uint8_t)(f004 >> 24);
    out[12] = (uint8_t)f724; out[13] = (uint8_t)(f724 >> 8);
    out[14] = (uint8_t)(f724 >> 16); out[15] = (uint8_t)(f724 >> 24);
    out[16] = (uint8_t)f728; out[17] = (uint8_t)(f728 >> 8);
    out[18] = (uint8_t)(f728 >> 16); out[19] = (uint8_t)(f728 >> 24);
    out[20] = (uint8_t)f72c; out[21] = (uint8_t)(f72c >> 8);
    out[22] = (uint8_t)(f72c >> 16); out[23] = (uint8_t)(f72c >> 24);
}

void usb_transport_dispatch_default(const uint8_t *cmd) {
    BC_DISPATCH((void *)(uintptr_t)cmd);
}
