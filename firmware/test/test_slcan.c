/* Host-Tests fuer Binaer-TX, Kanal-Selektion, RX-Tags und Diagnose.
 * Die ASCII-Parser-/Formatter-Tests wurden mit op 0x20 in FW v0.8
 * entfernt. Host-only: gcc -std=c11 -Iinclude test/... (Makefile target test).
 */
#include <stdio.h>
#include <string.h>
#include "cancase/candriver.h"
#include "cancase/op_dispatch.h"
#include "cancase/usb_transport.h"
#include "usb_transport_host.h"


static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#ifdef HOST_TESTS
static void t_bin_tx(void)
{
    uint8_t p[SLCAN_BIN_TX_PAYLOAD_LEN] = {0};
    static const uint8_t expected[8] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77
    };
    can_frame_t f;

    /* Standardframe, DLC 8: ID little-endian und alle Datenbytes exakt. */
    p[2] = 8;
    p[4] = 0x23; p[5] = 0x01;       /* 0x123 LE */
    memcpy(&p[8], expected, sizeof expected);
    memset(&f, 0, sizeof f);
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) ==
          (int)SLCAN_BIN_TX_PAYLOAD_LEN);
    CHECK(!f.extended && !f.rtr && f.dlc == 8 && f.id == 0x123);
    CHECK(memcmp(f.data, expected, sizeof expected) == 0);

    /* Standardframe mit DLC 0; die vollen acht Bytes bleiben im Frame. */
    memset(p, 0, sizeof p);
    p[4] = 0xFF; p[5] = 0x07;       /* 0x7FF LE */
    memcpy(&p[8], expected, sizeof expected);
    memset(&f, 0, sizeof f);
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) ==
          (int)SLCAN_BIN_TX_PAYLOAD_LEN);
    CHECK(!f.extended && !f.rtr && f.dlc == 0 && f.id == 0x7FF);
    CHECK(memcmp(f.data, expected, sizeof expected) == 0);

    /* Extended-RTR-Frame mit 29-Bit-ID und DLC 0. */
    memset(p, 0, sizeof p);
    p[0] = 1; p[1] = 1;
    p[4] = 0xDE; p[5] = 0xBC; p[6] = 0x1A;  /* 0x1ABCDE LE */
    memset(&f, 0, sizeof f);
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) ==
          (int)SLCAN_BIN_TX_PAYLOAD_LEN);
    CHECK(f.extended && f.rtr && f.dlc == 0 && f.id == 0x1ABCDE);

    /* Ungueltige Laengen und DLC werden mit -3 abgelehnt. */
    CHECK(slcan_parse_bin_tx(p, SLCAN_BIN_TX_PAYLOAD_LEN - 1u, &f) == -3);
    p[2] = 9;
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) == -3);

    /* Byte 3 ist seit v0.7 der Kanal: CH1 ist gueltig, CH2 nicht. */
    memset(p, 0, sizeof p);
    p[3] = 1;
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) ==
          (int)SLCAN_BIN_TX_PAYLOAD_LEN);
    p[3] = 2;
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) == -3);

    /* Flag-Werte und ID-Bereiche werden weiterhin validiert. */
    memset(p, 0, sizeof p);
    p[4] = 0x00; p[5] = 0x08;       /* Standard-ID 0x800 */
    CHECK(slcan_parse_bin_tx(p, sizeof p, &f) == -3);
}

static uint32_t test_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void t_channel_selectors(void)
{
    uint8_t p[9] = {0};

    /* Config-Payloads ohne neuntes Byte und 0x46 ohne Kanalbyte. */
    CHECK(slcan_config_channel(p, 8) == CAN_CH0);
    CHECK(slcan_diag_channel(p, 0) == CAN_CH0);

    p[8] = 1;
    CHECK(slcan_config_channel(p, 9) == CAN_CH1);
    p[8] = 2;
    CHECK(slcan_config_channel(p, 9) == -1);

    memset(p, 0, sizeof p);
    p[0] = 1;
    CHECK(slcan_diag_channel(p, 1) == CAN_CH1);
    p[0] = 2;
    CHECK(slcan_diag_channel(p, 1) == -1);
}

static void t_diag_ch1(void)
{
    uint8_t reply[SLCAN_DIAG_REPLY_LEN];
    const uint8_t *p = reply + 16;

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH1, CAN_ST_OPERATIONAL);
    host_sja_regs[1][0x0B] = 0x33;       /* ALC */
    host_sja_regs[1][0x0C] = 0x44;       /* ECC */
    host_sja_regs[1][0x03] = 0x20;       /* BEI */
    host_sja_regs[1][0x0F] = 0x11;       /* TXERR */
    host_sja_regs[1][0x0E] = 0x22;       /* RXERR */

    CHECK(slcan_build_diag_reply_ch(reply, sizeof reply, CAN_CH1) ==
          (int)SLCAN_DIAG_REPLY_LEN);
    CHECK(p[3] == CAN_ERR_ACTIVE);
    CHECK(p[24] == CAN_ST_OPERATIONAL);
    CHECK(p[26] == 0x11 && p[27] == 0x22);
    CHECK(p[28] == 0x44 && p[29] == 0x33);
    CHECK(test_get_le32(&p[30]) == 1);
    CHECK(host_sja_read_log[0] == ((1u << 8) | 0x0B));
    CHECK(slcan_build_diag_reply_ch(reply, sizeof reply,
                                    (can_channel_t)2) == -1);
}

static void t_diag_init_rc(void)
{
    uint8_t reply[SLCAN_DIAG_REPLY_LEN];
    const uint8_t *p = reply + 16;

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_STOPPED);
    usb_backend_diag_set_can_init_ch(CAN_CH0, CAN_INIT_ERR_COUNTER_VERIFY);
    CHECK(slcan_build_diag_reply_ch(reply, sizeof reply, CAN_CH0) ==
          (int)SLCAN_DIAG_REPLY_LEN);
    CHECK(p[2] == 0xFEu && (int8_t)p[2] == CAN_INIT_ERR_COUNTER_VERIFY);
    usb_backend_diag_set_can_init_ch(CAN_CH0, 0);
}

static void t_tx_trace_reply(void)
{
    uint8_t reply[SLCAN_TX_TRACE_REPLY_LEN];
    const uint8_t *p = reply + 16;
    can_frame_t frame = { .id = 0x123, .dlc = 0 };
    unsigned reads;

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][0x02] = 0x0C;       /* TBS | TCS */
    host_sja_regs[0][0x03] = 0x02;       /* TI */
    host_sja_regs[0][0x0C] = 0x5A;       /* ECC */
    host_sja_regs[0][0x0F] = 7;          /* TXERR */
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);

    reads = host_sja_read_count;
    CHECK(slcan_build_tx_trace_reply_ch(reply, sizeof reply, CAN_CH0) ==
          (int)SLCAN_TX_TRACE_REPLY_LEN);
    CHECK(host_sja_read_count == reads); /* RAM-only, kein IR-Clear */
    CHECK(SLCAN_TX_TRACE_PAYLOAD_LEN == 16u);
    CHECK(SLCAN_TX_TRACE_REPLY_LEN == 32u);
    CHECK(reply[4] == 0x48 && reply[12] == 16);
    CHECK(test_get_le32(&p[0]) == 1);
    CHECK((p[4] & 0x08u) != 0 && p[5] == 0x02 && p[6] == 0x5A);
    CHECK(p[7] == CAN_ERR_ACTIVE);
    CHECK(p[8] == 7 && p[9] == 7 && p[10] == 0);
    CHECK((int8_t)p[11] == CAN_TX_OK && p[12] == 1 && p[13] == 1);
    CHECK(p[14] == 0 && p[15] == 0);
    CHECK(slcan_build_tx_trace_reply_ch(reply, 16, CAN_CH0) == -1);
    CHECK(slcan_build_tx_trace_reply_ch(reply, sizeof reply,
                                        (can_channel_t)2) == -1);
}

static void t_rx_channel_tags(void)
{
    can_frame_t f = { .id = 0x100, .dlc = 1, .data = { 0xAA } };
    uint8_t recs[2 * USB_TRANSPORT_RXQ_REC];

    usb_transport_rxq_reset();
    usb_backend_slcan.on_rx(CAN_CH0, &f);
    f.id = 0x101;
    usb_backend_slcan.on_rx(CAN_CH1, &f);
    CHECK(usb_transport_rxq_drain(recs, 2) == 2);
    CHECK(recs[4] == CAN_CH0 && recs[USB_TRANSPORT_RXQ_REC + 4] == CAN_CH1);
    CHECK(recs[8] == 0x00 && recs[USB_TRANSPORT_RXQ_REC + 8] == 0x01);
    usb_transport_rxq_reset();
}

static uint16_t test_get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void test_op21_push(uint32_t id)
{
    can_frame_t f;

    memset(&f, 0, sizeof f);
    f.id = id;
    f.dlc = 1;
    f.data[0] = (uint8_t)id;
    usb_backend_slcan.on_rx(CAN_CH0, &f);
}

static int test_op21_exchange_pl2(uint32_t request_id, uint32_t ack_request_id,
                                  uint8_t max_records, uint8_t *reply,
                                  uint32_t cap, uint8_t pl2)
{
    uint8_t cmd[8 + SLCAN_OP21_CMD_PAYLOAD_LEN] = {0};
    const uint8_t *fw_reply = (const uint8_t *)host_usb_ctx + 0x524;
    uint32_t len;

    cmd[0] = 0x21;
    cmd[4] = pl2;
    cmd[8] = (uint8_t)request_id;
    cmd[9] = (uint8_t)(request_id >> 8);
    cmd[10] = (uint8_t)(request_id >> 16);
    cmd[11] = (uint8_t)(request_id >> 24);
    cmd[12] = (uint8_t)ack_request_id;
    cmd[13] = (uint8_t)(ack_request_id >> 8);
    cmd[14] = (uint8_t)(ack_request_id >> 16);
    cmd[15] = (uint8_t)(ack_request_id >> 24);
    cmd[16] = max_records;
    memcpy((uint8_t *)host_usb_ctx + 0x24, cmd, sizeof cmd);
    host_usb_recv_length = sizeof cmd;
    /* Hardware-Disassembly: BC_RECV liefert 1=ready, nicht sizeof(cmd).
     * Jeder OP21-Test muss genau diese Semantik durchlaufen. */
    host_usb_recv_ready_only = 1;
    usb_backend_slcan.poll();
    CHECK(host_usb_recv_calls > 0);
    len = SLCAN_OP21_REPLY_HDR_LEN +
          (uint32_t)fw_reply[8] * USB_TRANSPORT_RXQ_REC;
    CHECK(len <= cap);
    if (len <= cap)
        memcpy(reply, fw_reply, len);
    return (int)len;
}

static int test_op21_exchange(uint32_t request_id, uint32_t ack_request_id,
                              uint8_t max_records, uint8_t *reply,
                              uint32_t cap)
{
    return test_op21_exchange_pl2(request_id, ack_request_id, max_records,
                                  reply, cap, SLCAN_OP21_CMD_PAYLOAD_LEN);
}

static void test_op21_reply_header(const uint8_t *reply, uint32_t request_id,
                                   uint8_t errcode, uint8_t n)
{
    CHECK(test_get_le16(reply) == 0x00A1u);
    CHECK(test_get_le16(reply + 2) == errcode);
    CHECK(test_get_le32(reply + 4) == request_id);
    CHECK(reply[8] == n);
}

static void t_op21_peek_ack(void)
{
    uint8_t reply[SLCAN_OP21_REPLY_MAX];
    uint8_t first[2 * USB_TRANSPORT_RXQ_REC];
    uint8_t h, t, u;
    int len;

    host_usb_transport_reset();
    CHECK(usb_backend_slcan.init() == 0);
    test_op21_push(0x100);
    test_op21_push(0x101);
    test_op21_push(0x102);

    /* Peek: zwei Records, Tail und Belegung bleiben unveraendert. */
    len = test_op21_exchange(1, 0, 2, reply, sizeof reply);
    CHECK(len == 9 + 2 * 20);
    test_op21_reply_header(reply, 1, 0, 2);
    CHECK(test_get_le32(reply + 9 + 8) == 0x100);
    CHECK(test_get_le32(reply + 9 + 20 + 8) == 0x101);
    memcpy(first, reply + 9, sizeof first);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 3 && t == 0);

    /* Neuer Request ohne ACK: identische Re-Emission, nur ID wird
     * mitgefuehrt; max_records wird auf den bestehenden Stage nicht
     * erneut angewandt. */
    len = test_op21_exchange(2, 0, 16, reply, sizeof reply);
    CHECK(len == 9 + 2 * 20);
    test_op21_reply_header(reply, 2, 0, 2);
    CHECK(memcmp(reply + 9, first, sizeof first) == 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 3 && t == 0);

    /* Falscher ACK ist kein Commit, aber auch diese Re-Emission traegt
     * ihre neue Request-ID als aktuelle Staging-ID. */
    len = test_op21_exchange(3, 999, 16, reply, sizeof reply);
    test_op21_reply_header(reply, 3, 0, 2);
    CHECK(memcmp(reply + 9, first, sizeof first) == 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 3 && t == 0);

    /* Passender ACK commitet genau den alten Zwei-Record-Block und
     * peeked anschliessend den verbleibenden Record. */
    len = test_op21_exchange(4, 3, 2, reply, sizeof reply);
    CHECK(len == 9 + 20);
    test_op21_reply_header(reply, 4, 0, 1);
    CHECK(test_get_le32(reply + 9 + 8) == 0x102);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 1 && t == 2);

    /* ACK des neuen Stages + leerer Folge-Peek; wiederholter alter ACK
     * darf nichts weiter committen. */
    len = test_op21_exchange(5, 4, 16, reply, sizeof reply);
    CHECK(len == 9);
    test_op21_reply_header(reply, 5, 0, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);
    len = test_op21_exchange(6, 4, 16, reply, sizeof reply);
    CHECK(len == 9);
    test_op21_reply_header(reply, 6, 0, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);
}

static void t_op21_reject_preserves_stage(void)
{
    uint8_t reply[SLCAN_OP21_REPLY_MAX];
    uint8_t h, t, u;
    int len;

    host_usb_transport_reset();
    CHECK(usb_backend_slcan.init() == 0);
    test_op21_push(0x200);
    len = test_op21_exchange(10, 0, 1, reply, sizeof reply);
    test_op21_reply_header(reply, 10, 0, 1);

    /* Auch eine falsche Payload-Laenge wird trotz BC_RECV=1=ready
     * abgelehnt und veraendert den offenen Stage nicht. Da das Payload-
     * Layout ungueltig ist, bleibt die Request-ID im Fehler-Reply 0. */
    len = test_op21_exchange_pl2(99, 0, 1, reply, sizeof reply, 8);
    CHECK(len == 9);
    test_op21_reply_header(reply, 0, 2, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 1 && t == 0);

    /* Ungueltiges max_records erzeugt einen Fehler-Reply und veraendert
     * weder Stage-ID noch Records noch Ring-Tail. */
    len = test_op21_exchange(11, 0, 17, reply, sizeof reply);
    CHECK(len == 9);
    test_op21_reply_header(reply, 11, 2, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 1 && t == 0);

    /* ID 0 ist reserviert und darf keinen nicht committbaren Stage
     * erzeugen; auch dieser Fehler laesst den bestehenden Stage unveraendert. */
    len = test_op21_exchange(0, 0, 1, reply, sizeof reply);
    CHECK(len == 9);
    test_op21_reply_header(reply, 0, 2, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 1 && t == 0);

    len = test_op21_exchange(12, 10, 1, reply, sizeof reply);
    CHECK(len == 9);
    test_op21_reply_header(reply, 12, 0, 0);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);
}

static void t_diag_v4_layout(void)
{
    uint8_t reply[SLCAN_DIAG_REPLY_LEN];
    const uint8_t *p = reply + 16;
    int n;

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][0x0B] = 0x2A;       /* ALC */
    host_sja_regs[0][0x0C] = 0x35;       /* ECC */
    host_sja_regs[0][0x03] = 0xF4;       /* DOI/EPI/BEI/ALI/EWI */
    host_sja_regs[0][0x0F] = 0x60;       /* TXERR */
    host_sja_regs[0][0x0E] = 0x7F;       /* RXERR */

    n = slcan_build_diag_reply(reply, sizeof reply);
    CHECK(n == (int)SLCAN_DIAG_REPLY_LEN);
    CHECK(SLCAN_DIAG_PAYLOAD_LEN == 42u);
    CHECK(SLCAN_DIAG_REPLY_LEN == 58u && SLCAN_DIAG_REPLY_LEN < 64u);
    CHECK(reply[0] == 0x90 && reply[4] == 0x46);
    CHECK(reply[12] == 42 && reply[13] == 0 && reply[14] == 0 && reply[15] == 0);
    CHECK(p[26] == 0x60 && p[27] == 0x7F);
    CHECK(p[28] == 0x35 && p[29] == 0x2A);
    CHECK(test_get_le32(&p[30]) == 1);   /* bus_error */
    CHECK(test_get_le32(&p[34]) == 1);   /* arb_lost */
    CHECK(test_get_le32(&p[38]) == 1);   /* overrun */
    CHECK(slcan_build_diag_reply(reply, 16) == -1);

    /* 255 weitere BEI-Events: 256 = 00 01 00 00 LE im Payload. */
    for (unsigned i = 0; i < 255; i++) {
        host_sja_regs[0][0x03] = 0x20;   /* BEI */
        host_sja_regs[0][0x0B] = 0x2A;
        host_sja_regs[0][0x0C] = 0x35;
        CHECK(slcan_build_diag_reply(reply, sizeof reply) ==
              (int)SLCAN_DIAG_REPLY_LEN);
    }
    CHECK(test_get_le32(&p[30]) == 256);
    CHECK(p[30] == 0x00 && p[31] == 0x01 && p[32] == 0x00 && p[33] == 0x00);
    CHECK(test_get_le32(&p[34]) == 1 && test_get_le32(&p[38]) == 1);

    /* Clear-on-Read: ohne neues IR-Ereignis keine Doppelzählung. */
    n = slcan_build_diag_reply(reply, sizeof reply);
    CHECK(n == (int)SLCAN_DIAG_REPLY_LEN);
    CHECK(test_get_le32(&p[30]) == 256);
}
#endif

int main(void)
{
#ifdef HOST_TESTS
    t_channel_selectors();
    t_bin_tx();
    t_diag_ch1();
    t_diag_init_rc();
    t_diag_v4_layout();
    t_tx_trace_reply();
    t_rx_channel_tags();
    t_op21_peek_ack();
    t_op21_reject_preserves_stage();
#endif
    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
