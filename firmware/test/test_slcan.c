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

int main(void)
{
    t_std_tx();
    t_std_dlc_boundary();
    t_ext_tx();
    t_rtr();
    t_invalid_and_fragments();
    t_overlong_and_garbage_tail();
    t_format_rx();
    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
