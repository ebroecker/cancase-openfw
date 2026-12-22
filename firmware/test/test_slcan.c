/* Charakterisierungstests: pinnen das VERHALTEN der slcan-Parser/Formatter
 * (Stand vor dem organisatorischen Refactoring). Diese Tests beschreiben,
 * was der Code TUT — nicht, was er idealerweise tun sollte. Sie muessen
 * vor UND nach dem Refactoring identisch bestehen, damit die Umstellung
 * als verhaltensidentisch belegt ist.
 *
 * Host-only: gcc -std=c11 -Iinclude test/... (siehe Makefile target test).
 */
#include <stdio.h>
#include <string.h>
#include "cancase/candriver.h"
#include "cancase/slcan_example.h"
#include "cancase/usb_transport.h"

int slcan_parse_tx(const char *cmd, int len, can_frame_t *f);
int slcan_format_rx(const can_frame_t *f, char *out, int cap);

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void t_std_tx(void)
{
    can_frame_t f = {0};
    const char *c = "t100855AA55AA55AA55AA";
    CHECK(slcan_parse_tx(c, (int)strlen(c), &f) == 21);
    CHECK(f.id == 0x100 && f.dlc == 8 && !f.extended && !f.rtr);
    CHECK(f.data[0] == 0x55 && f.data[1] == 0xAA && f.data[7] == 0xAA);
}

static void t_std_dlc_boundary(void)
{
    /* DLC 0: nur cmd+id+dlc-Zeichen */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("t1230", 5, &f) == 5);
        CHECK(f.id == 0x123 && f.dlc == 0 && !f.rtr && !f.extended);
    }
    /* DLC 1 */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("t1231AB", 7, &f) == 7);
        CHECK(f.dlc == 1 && f.data[0] == 0xAB);
    }
    /* DLC 8 exakt (Boundary) */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("t12381122334455667788", 21, &f) == 21);
        CHECK(f.dlc == 8 && f.data[7] == 0x88);
    }
    /* DLC 9 ungueltig */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("t1239", 5, &f) == -1);
    }
}

static void t_ext_tx(void)
{
    can_frame_t f = {0};
    const char *c = "T01ABCDEF8C9C9C9C9C9C9C9C9C";
    CHECK(slcan_parse_tx(c, (int)strlen(c), &f) == 26);
    CHECK(f.id == 0x1ABCDEF && f.dlc == 8 && f.extended && !f.rtr);
    CHECK(f.data[0] == 0xC9 && f.data[7] == 0xC9);
    /* 29-Bit-Grenze: 0x1FFFFFFF ok, 0x20000000 ungueltig */
    {   can_frame_t g = {0};
        CHECK(slcan_parse_tx("T1FFFFFFF0", 10, &g) == 10);
        CHECK(g.id == 0x1FFFFFFFu && g.extended && g.dlc == 0);
        CHECK(slcan_parse_tx("T200000000", 10, &g) == -1);
    }
}

static void t_rtr(void)
{
    /* std RTR: r<id3><dlc>, KEINE Datenbytes */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("r1000", 5, &f) == 5);
        CHECK(f.id == 0x100 && f.rtr && !f.extended && f.dlc == 0);
    }
    /* ext RTR: R<id8><dlc> */
    {   can_frame_t f = {0};
        CHECK(slcan_parse_tx("R01ABCDEF2", 10, &f) == 10);
        CHECK(f.id == 0x1ABCDEF && f.rtr && f.extended && f.dlc == 2);
    }
}

static void t_invalid_and_fragments(void)
{
    can_frame_t f = {0};
    /* ungültige Hex-Zeichen */
    CHECK(slcan_parse_tx("t1G08", 5, &f) == -1);
    CHECK(slcan_parse_tx("t100855ZZ55AA55AA55AA", 21, &f) == -1);
    /* ID ausserhalb des Bereichs */
    CHECK(slcan_parse_tx("t8008", 5, &f) == -1);    /* std > 0x7FF */
    /* truncated: zu kurz fuer cmd+id+dlc bzw. fuer die Daten */
    CHECK(slcan_parse_tx("t1008", 3, &f) == -1);
    CHECK(slcan_parse_tx("t100855AA", 8, &f) == -1); /* DLC 8, nur 2 B Daten */
    CHECK(slcan_parse_tx("t", 1, &f) == -1);
    CHECK(slcan_parse_tx("", 0, &f) == -1);
    /* unbekanntes Kommandobuchstabe */
    CHECK(slcan_parse_tx("X100", 4, &f) == -1);
    CHECK(slcan_parse_tx("x100", 4, &f) == -1);
    /* NULL/Guards */
    CHECK(slcan_parse_tx(NULL, 4, &f) == -1);
    /* CR/LF und Leerzeichen werden NICHT getolliert (Parser kennt nur
     * geschlossene Hex-Zeilen; Zeilenassembly ist Host-Aufgabe) */
    CHECK(slcan_parse_tx("t100\r", 5, &f) == -1);
    CHECK(slcan_parse_tx("t100\n", 5, &f) == -1);
    CHECK(slcan_parse_tx("t 100", 5, &f) == -1);
    CHECK(slcan_parse_tx("t100 ", 5, &f) == -1);
}

static void t_overlong_and_garbage_tail(void)
{
    can_frame_t f = {0};
    /* Ueberlange Eingabe: DLC<=8, Rest wird IGNORIERT (konsumierte
     * Laenge bleibt 21) — charakterisiert, nicht gewuenscht-ideal. */
    CHECK(slcan_parse_tx("t100855AA55AA55AA55AAFFFFFFFFFF", 32, &f) == 21);
    CHECK(f.dlc == 8 && f.data[7] == 0xAA);
}

static void t_format_rx(void)
{
    char out[64];
    /* exakte RX-Formatierung std */
    {   can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false,
                          .data = {0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA} };
        int n = slcan_format_rx(&f, out, sizeof out);
        CHECK(n == 22);
        CHECK(memcmp(out, "t100855AA55AA55AA55AA\r", 22) == 0);
    }
    /* ext: Roundtrip parse->format */
    {   can_frame_t f = {0};
        const char *c = "T01ABCDEF8C9C9C9C9C9C9C9C9C";
        CHECK(slcan_parse_tx(c, 26, &f) == 26);
        int n = slcan_format_rx(&f, out, sizeof out);
        CHECK(n == 27);
        CHECK(memcmp(out, c, 26) == 0);
        CHECK(out[26] == '\r');
    }
    /* std RTR: "r100\r" — Format gibt DLC aus, keine Daten */
    {   can_frame_t f = { .id = 0x100, .dlc = 0, .extended = false, .rtr = true };
        int n = slcan_format_rx(&f, out, sizeof out);
        CHECK(n == 6);
        CHECK(memcmp(out, "r1000\r", 6) == 0);
    }
    /* DLC-Grenzen in der Formatierung: DLC 0 und DLC 8 */
    {   can_frame_t f = { .id = 0x123, .dlc = 0, .extended = false, .rtr = false };
        CHECK(slcan_format_rx(&f, out, sizeof out) == 6);
        CHECK(memcmp(out, "t1230\r", 6) == 0);
    }
    /* Puffer zu klein -> -1, kein Overflow */
    {   can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false,
                          .data = {0} };
        CHECK(slcan_format_rx(&f, out, 10) == -1);
        CHECK(slcan_format_rx(&f, NULL, 64) == -1);
    }
}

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

    /* Alte 0x22-Payloads ohne neuntes Byte und 0x46 ohne Kanalbyte. */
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
    CHECK(p[3] == CAN_ST_OPERATIONAL);
    CHECK(p[26] == 0x11 && p[27] == 0x22);
    CHECK(p[28] == 0x44 && p[29] == 0x33);
    CHECK(test_get_le32(&p[30]) == 1);
    CHECK(host_sja_read_log[0] == ((1u << 8) | 0x0B));
    CHECK(slcan_build_diag_reply_ch(reply, sizeof reply,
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
    t_std_tx();
    t_std_dlc_boundary();
    t_ext_tx();
    t_rtr();
    t_invalid_and_fragments();
    t_overlong_and_garbage_tail();
    t_format_rx();
#ifdef HOST_TESTS
    t_channel_selectors();
    t_bin_tx();
    t_diag_ch1();
    t_diag_v4_layout();
    t_rx_channel_tags();
#endif
    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
