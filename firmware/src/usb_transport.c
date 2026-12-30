/* usb_transport.c, Layer 1: bootcode USB transport (device side).
 *
 * Chunking, capacities, transport addresses and drain-gate pause remain
 * unchanged. v0.15 only adds a bounded reply drain before the
 * next command fetch.
 */
#include "cancase/usb_transport.h"
#include <stdbool.h>

#ifdef HOST_TESTS
#include "usb_transport_host.h"
#define BC_RECV     host_usb_recv
#define BC_DISPATCH host_usb_dispatch
#define BC_SEND     host_usb_send
static uintptr_t ctx_ptr(void) {
    return (uintptr_t)host_usb_ctx;
}
#else
/* ---- bootcode transport primitives (proven addresses) ------------------- */
#define BC_RECV     ((int (*)(uint32_t *))0x0101491Cu)
#define BC_DISPATCH ((void (*)(void *))0x010101E0u)
#define BC_SEND     ((void (*)(void))0x010146D8u)
#define DEV_SLOT    0x0000A380u
#define CTX_OFF     0x48u

static uintptr_t ctx_ptr(void) {
    return (uintptr_t)*(volatile uint32_t *)DEV_SLOT + CTX_OFF;
}
#endif

void usb_transport_send(const uint8_t *data, const uint32_t len) {
    uintptr_t c = ctx_ptr();
    volatile uint32_t *off_p = (volatile uint32_t *)(uintptr_t)(c + 0x724);
    volatile uint32_t *pen_p = (volatile uint32_t *)(uintptr_t)(c + 0x728);
    volatile uint32_t *act_p = (volatile uint32_t *)(uintptr_t)(c + 0x72c);
    uint8_t *buf = (uint8_t *)(uintptr_t)(c + 0x524);
    /* Transport validation (phase D, run_A/run_B/verify + bc_main.dis):
     * BC_SEND (0x010146D8) sends exactly ONE chunk PER call
     *   chunk = min([ctx+0x728] pending, [ctx+0x00] limit (=0x40, live))
     * from 0x524+ctx+[ctx+0x724] into the FPGA FIFO and sets [ctx+0x72c]=1.
     * The BOOTCODE drains the subsequent chunks in its main loop (0x14d30):
     *   if (0x72c==1) { if (0x728!=0) BC_SEND(); else 0x72c=0; }
     * Back-to-back BC_SENDs from a tight loop overflow the FPGA FIFO
     * (128 B = 2 USB packets deep, measured: N=200 -> only 128 B arrived).
     * Therefore 1:1 like the bootcode: HERE first chunk + set up queue,
     * usb_transport_poll() drains the rest at the main-loop cadence.
     * Capacity 0x724-0x524 = 512 B (max. reply 416). */
    if (len == 0u || len > 0x200u) return;
    if (*act_p != 0u && *pen_p != 0u) return;   /* Previous reply still
                                        running: discard (cannot occur in our
                                        single-threaded op handler;
                                        defensive) */
    for (uint32_t i = 0; i < len; i++)
        buf[i] = data[i];
    *off_p = 0u;
    *pen_p = len;
    BC_SEND();                           /* first chunk goes out immediately */
}

/* Unchanged drain gate: ~0.3 ms between chunk pushes and after the
 * last chunk of a multi-chunk reply. */
static void usb_drain_gate(void) {
#ifdef HOST_TESTS
    host_usb_drain_gate();
#else
    volatile uint32_t n = 2000u;
    while (n--) { }
#endif
}

/* Service routine for draining reply chunks. Called by
 * usb_transport_poll() before every command fetch. */
static void usb_send_service(void) {
    uintptr_t c = ctx_ptr();
    volatile uint32_t *pen_p = (volatile uint32_t *)(uintptr_t)(c + 0x728);
    volatile uint32_t *act_p = (volatile uint32_t *)(uintptr_t)(c + 0x72c);
    if (*act_p != 1u) return;
    if (*pen_p != 0u) {
        /* If we push chunks faster than the FPGA FIFO drains, the
         * USB stream arrives shifted with prefix garbage. */
        usb_drain_gate();
        BC_SEND();                       /* next chunk */
    } else {
        *act_p = 0u;                     /* reply fully delivered */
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
static volatile bool s_rt_locked;               /* un-ACKed peek stage */

void usb_transport_rxq_push(const uint8_t *rec) {
    uint8_t next = (uint8_t)((s_rh + 1u) % USB_TRANSPORT_RXQ_N);
    uint8_t *s;

    if (next == s_rt) {
        /* While records are staged un-ACKed, they must not be lost through
         * overwrite-oldest. The ring remains limited to 15 usable
         * slots; additional records are then discarded and
         * remain visible as loss via rx_count/delivered records. */
        if (s_rt_locked)
            return;
        s_rt = (uint8_t)((s_rt + 1u) % USB_TRANSPORT_RXQ_N);
    }
    s = s_rxq[s_rh];
    for (unsigned i = 0; i < USB_TRANSPORT_RXQ_REC; i++) s[i] = rec[i];
    s_rh = next;
}

int usb_transport_rxq_peek(uint8_t *out, int max_rec) {
    int n = 0;
    uint8_t tail = s_rt;

    if (max_rec < 0) return 0;
    while (tail != s_rh && n < max_rec) {
        const uint8_t *s = s_rxq[tail];
        uint8_t *d = out + (uint32_t)n * USB_TRANSPORT_RXQ_REC;
        for (unsigned i = 0; i < USB_TRANSPORT_RXQ_REC; i++) d[i] = s[i];
        n++;
        tail = (uint8_t)((tail + 1u) % USB_TRANSPORT_RXQ_N);
    }
    if (n > 0)
        s_rt_locked = true;
    return n;
}

void usb_transport_rxq_commit(int n) {
    uint8_t used = (uint8_t)((uint8_t)(s_rh - s_rt) % USB_TRANSPORT_RXQ_N);

    if (n < 0) return;
    if ((uint8_t)n > used) n = used;
    while (n-- > 0)
        s_rt = (uint8_t)((s_rt + 1u) % USB_TRANSPORT_RXQ_N);
    s_rt_locked = false;
}

int usb_transport_rxq_drain(uint8_t *out, int max_rec) {
    int n = usb_transport_rxq_peek(out, max_rec);
    usb_transport_rxq_commit(n);
    return n;
}

void usb_transport_rxq_reset(void) {
    s_rh = s_rt = 0;
    s_rt_locked = false;
}

void usb_transport_rxq_state(uint8_t *head, uint8_t *tail, uint8_t *used) {
    *head = s_rh; *tail = s_rt;
    *used = (uint8_t)((uint8_t)(s_rh - s_rt) % USB_TRANSPORT_RXQ_N);
}

/* ---- command fetch -------------------------------------------------------- */
/* Regression test 2026-12-18: s_cmd copy layer reverted.
 * usb_transport_cmd() points directly to ctx + 0x24 again (old direct path).
 * No USB, CAN, timer or op-handler changes. */
static int     s_cmd_len;

int usb_transport_poll(void) {
    uint32_t plen = 0;
    uintptr_t c = ctx_ptr();
    volatile uint32_t *pen_p = (volatile uint32_t *)(uintptr_t)(c + 0x728);
    volatile uint32_t *act_p = (volatile uint32_t *)(uintptr_t)(c + 0x72c);

    s_cmd_len = 0;
    /* v0.15: Never fetch a new command while a reply
     * is still active. Otherwise usb_transport_send() can silently
     * discard that reply; the host then times out/retries and worsens the
     * reply backlog. A maximum of seven service passes covers a
     * 416-B reply (7 chunks). At about 0.3 ms drain gate per chunk, this is
     * roughly 2-3 ms additional worst-case latency. If the reply remains
     * active afterwards, draining continues on the next poll; there is
     * no unbounded wait and no command fetch. */
    for (unsigned i = 0; i < USB_TRANSPORT_DRAIN_MAX && *act_p != 0u; i++) {
        usb_send_service();
        /* The previous main-loop cadence still allowed time after the last
         * chunk before active was cleared and the next command fetched.
         * The bounded loop must not omit this pause, otherwise the following
         * reply can overtake the final chunk in the FIFO. A single-chunk
         * reply enters here with pen==0: service clears active immediately;
         * there is no additional latency there. */
        if (*act_p == 1u && *pen_p == 0u)
            usb_drain_gate();
    }
    if (*act_p != 0u)
        return 0;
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
    uintptr_t c = ctx_ptr();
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
