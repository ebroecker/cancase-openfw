/* Host-Unit-Tests gegen die usb_transport-Schnittstelle.
 * Abgedeckt: RX-Ring, Kommandoabruf und bounded Reply-Drain. Die
 * Transport-Primitiven werden durch den Host-Mock ersetzt.
 * gcc -std=c11 -Iinclude -Itest -DHOST_TESTS \
 *     src/usb_transport.c test/usb_transport_host.c test/test_usb_transport.c
 */
#include <stdio.h>
#include <string.h>
#include "cancase/usb_transport.h"
#include "usb_transport_host.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint32_t *ctx_reg(uint32_t off)
{
    return &host_usb_ctx[off / sizeof(uint32_t)];
}

static void queue_command(const uint8_t *cmd, uint32_t len)
{
    memcpy((uint8_t *)host_usb_ctx + 0x24, cmd, len);
    host_usb_recv_length = len;
}

static void test_command_fetch(void)
{
    static const uint8_t cmd[] = { 0x33, 0x01, 0x02, 0x03 };
    uint8_t out[sizeof cmd];

    host_usb_transport_reset();
    queue_command(cmd, sizeof cmd);
    CHECK(usb_transport_poll() == (int)sizeof cmd);
    CHECK(host_usb_recv_calls == 1);
    CHECK(usb_transport_receive(out, sizeof out) == (int)sizeof out);
    CHECK(memcmp(out, cmd, sizeof cmd) == 0);
}

static void test_single_chunk_reply_unchanged(void)
{
    static const uint8_t cmd[] = { 0x46, 0x00 };
    uint8_t reply[17];
    uint8_t out[sizeof cmd];

    host_usb_transport_reset();
    for (unsigned i = 0; i < sizeof reply; i++) reply[i] = (uint8_t)i;
    usb_transport_send(reply, sizeof reply);
    CHECK(host_usb_send_calls == 1);
    CHECK(*ctx_reg(0x728) == 0);
    CHECK(*ctx_reg(0x72c) == 1);

    queue_command(cmd, sizeof cmd);
    CHECK(usb_transport_poll() == (int)sizeof cmd);
    CHECK(host_usb_send_calls == 1); /* kein zusaetzlicher Chunk */
    CHECK(host_usb_recv_calls == 1);
    CHECK(host_usb_drain_gate_calls == 0); /* Einzelchunk-Latenz unveraendert */
    CHECK(host_usb_recv_final_pending == 0);
    CHECK(*ctx_reg(0x72c) == 0);
    CHECK(usb_transport_receive(out, sizeof out) == (int)sizeof out);
    CHECK(memcmp(out, cmd, sizeof cmd) == 0);
}

static void test_multi_chunk_reply_then_new_reply(void)
{
    static const uint8_t cmd[] = { 0x21, 0x00, 0x00, 0x00 };
    static const uint8_t next_reply[] = {
        0x90, 0x00, 0x00, 0x00, 0x33, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00
    };
    uint8_t reply[296];

    host_usb_transport_reset();
    for (unsigned i = 0; i < sizeof reply; i++) reply[i] = (uint8_t)i;
    usb_transport_send(reply, sizeof reply);
    queue_command(cmd, sizeof cmd);
    CHECK(*ctx_reg(0x728) != 0);
    CHECK(*ctx_reg(0x72c) == 1);

    /* Der pending Reply wird vollstaendig entleert, erst danach wird das
     * neue Kommando abgerufen. 296 B benoetigen fuenf Chunks insgesamt. */
    CHECK(usb_transport_poll() == (int)sizeof cmd);
    CHECK(host_usb_send_calls == 5);
    CHECK(host_usb_recv_calls == 1);
    CHECK(host_usb_drain_gate_calls == 5); /* 4x vor Chunk + 1x nach finalem */
    CHECK(host_usb_recv_final_pending == 0); /* kein Overtake des letzten Chunks */
    CHECK(*ctx_reg(0x728) == 0);
    CHECK(*ctx_reg(0x72c) == 0);

    /* Der Reply auf das eben abgerufene Kommando wird nicht mehr still
     * verworfen, weil kein Reply mehr in flight ist. */
    usb_transport_send(next_reply, sizeof next_reply);
    CHECK(host_usb_send_calls == 6);
    CHECK(memcmp((uint8_t *)host_usb_ctx + 0x524,
                 next_reply, sizeof next_reply) == 0);
}

static void test_max_reply_drains_within_bound(void)
{
    static const uint8_t cmd[] = { 0x33, 0x00 };
    uint8_t reply[416];

    host_usb_transport_reset();
    memset(reply, 0x5a, sizeof reply);
    usb_transport_send(reply, sizeof reply);
    queue_command(cmd, sizeof cmd);

    CHECK(usb_transport_poll() == (int)sizeof cmd);
    CHECK(host_usb_send_calls == USB_TRANSPORT_DRAIN_MAX);
    CHECK(host_usb_recv_calls == 1);
    CHECK(host_usb_drain_gate_calls == USB_TRANSPORT_DRAIN_MAX);
    CHECK(host_usb_recv_final_pending == 0);
    CHECK(*ctx_reg(0x72c) == 0);
}

static void test_stalled_drain_is_bounded(void)
{
    static const uint8_t cmd[] = { 0x21, 0x00, 0x00, 0x00 };
    uint8_t reply[296];

    host_usb_transport_reset();
    memset(reply, 0xa5, sizeof reply);
    usb_transport_send(reply, sizeof reply);
    queue_command(cmd, sizeof cmd);
    host_usb_send_stall = 1;

    CHECK(usb_transport_poll() == 0);
    CHECK(host_usb_send_calls == 1 + USB_TRANSPORT_DRAIN_MAX);
    CHECK(host_usb_recv_calls == 0); /* kein Kommandoabruf waehrend Reply */
    CHECK(host_usb_drain_gate_calls == USB_TRANSPORT_DRAIN_MAX);
    CHECK(*ctx_reg(0x72c) == 1);

    /* Definiertes Weiterarbeiten im naechsten Poll, kein Haenger. */
    host_usb_send_stall = 0;
    CHECK(usb_transport_poll() == (int)sizeof cmd);
    CHECK(host_usb_recv_calls == 1);
    CHECK(host_usb_drain_gate_calls == USB_TRANSPORT_DRAIN_MAX + 5);
    CHECK(host_usb_recv_final_pending == 0);
    CHECK(*ctx_reg(0x72c) == 0);
}

static void test_rx_ring(void)
{
    uint8_t rec[USB_TRANSPORT_RXQ_REC];
    uint8_t out[USB_TRANSPORT_RXQ_N * USB_TRANSPORT_RXQ_REC];
    uint8_t h, t, u;
    int n;

    usb_transport_rxq_reset();
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(h == 0 && t == 0 && u == 0);

    /* FIFO-Reihenfolge ueber 3 Records */
    for (int k = 0; k < 3; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)k;
        usb_transport_rxq_push(rec);
    }
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 3);
    n = usb_transport_rxq_drain(out, USB_TRANSPORT_RXQ_N);
    CHECK(n == 3);
    for (int k = 0; k < 3; k++) CHECK(out[k * USB_TRANSPORT_RXQ_REC] == k);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);

    /* Vollstand: Head-Write + Tail-Advance bei Vollstand -> maximal
     * USB_TRANSPORT_RXQ_N - 1 Records nutzbar (ein wasted Slot). */
    for (unsigned k = 0; k < USB_TRANSPORT_RXQ_N + 2u; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)k;
        usb_transport_rxq_push(rec);
    }
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == USB_TRANSPORT_RXQ_N - 1);
    n = usb_transport_rxq_drain(out, USB_TRANSPORT_RXQ_N);
    CHECK(n == USB_TRANSPORT_RXQ_N - 1);
    CHECK(out[0] == 3);
    CHECK(out[(USB_TRANSPORT_RXQ_N - 2) * USB_TRANSPORT_RXQ_REC] ==
          (uint8_t)(USB_TRANSPORT_RXQ_N + 1));

    /* max_rec-Begrenzung: Teil-Drain, Rest bleibt */
    usb_transport_rxq_reset();
    for (int k = 0; k < 5; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)(0x10 + k);
        usb_transport_rxq_push(rec);
    }
    n = usb_transport_rxq_drain(out, 2);
    CHECK(n == 2 && out[0] == 0x10 && out[USB_TRANSPORT_RXQ_REC] == 0x11);
    n = usb_transport_rxq_drain(out, 10);
    CHECK(n == 3 && out[0] == 0x12);

    usb_transport_rxq_reset();
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0);
}

static void test_rx_peek_commit(void)
{
    uint8_t rec[USB_TRANSPORT_RXQ_REC];
    uint8_t out[USB_TRANSPORT_RXQ_N * USB_TRANSPORT_RXQ_REC];
    uint8_t h, t, u;

    usb_transport_rxq_reset();
    for (int k = 0; k < 4; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)(0x20 + k);
        usb_transport_rxq_push(rec);
    }

    CHECK(usb_transport_rxq_peek(out, 2) == 2);
    CHECK(out[0] == 0x20 && out[USB_TRANSPORT_RXQ_REC] == 0x21);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 4 && t == 0); /* Peek konsumiert nichts. */
    CHECK(usb_transport_rxq_peek(out, 2) == 2 && out[0] == 0x20);

    usb_transport_rxq_commit(2);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 2 && t == 2);
    CHECK(usb_transport_rxq_peek(out, 16) == 2);
    CHECK(out[0] == 0x22 && out[USB_TRANSPORT_RXQ_REC] == 0x23);

    /* Commit ist auf die tatsaechliche Belegung begrenzt, kein Unterlauf. */
    usb_transport_rxq_commit(99);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);
    usb_transport_rxq_commit(1);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);

    /* Ein un-ACKter Stage darf auch bei Vollauslastung nicht durch
     * overwrite-oldest ueberschrieben werden. Neue Records werden dann
     * verworfen; Tail und die bereits gestagten Bytes bleiben stabil. */
    usb_transport_rxq_reset();
    for (int k = 0; k < 3; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)(0x40 + k);
        usb_transport_rxq_push(rec);
    }
    CHECK(usb_transport_rxq_peek(out, 2) == 2);
    for (int k = 0; k < 30; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)(0x80 + k);
        usb_transport_rxq_push(rec);
    }
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == USB_TRANSPORT_RXQ_N - 1 && t == 0);
    CHECK(usb_transport_rxq_peek(out, 2) == 2);
    CHECK(out[0] == 0x40 && out[USB_TRANSPORT_RXQ_REC] == 0x41);
    usb_transport_rxq_commit(2);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(t == 2 && u == USB_TRANSPORT_RXQ_N - 3);
}

int main(void)
{
    test_command_fetch();
    test_single_chunk_reply_unchanged();
    test_multi_chunk_reply_then_new_reply();
    test_max_reply_drains_within_bound();
    test_stalled_drain_is_bounded();
    test_rx_ring();
    test_rx_peek_commit();

    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
