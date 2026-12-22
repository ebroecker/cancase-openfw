/* SOLL-Regressionstests (Audit, kein Fix-Auftrag) gegen die
 * PRODUKTIONSFUNKTIONEN aus slcan_example.c.
 *
 * Kennzeichnung: Tests mit [SOLL-STRENG] codieren VERLANGTES Verhalten,
 * das der Produktionsstand evtl. noch nicht erfuellt — ROT ist ein
 * Befund, kein Testfehler. Die bestehenden Charakterisierungstests
 * (test_slcan.c) bleiben unveraendert.
 *
 * NICHT hier drin (OFFEN, siehe Bericht): op 0x50 und die Command-/Reply-
 * Verarbeitung — die Handler sind static in slc_poll(); es gibt keine
 * produktive Test-Schnittstelle, und in DIESEM Auftrag wird keine
 * eingebaut.
 *
 * Link: gcc -std=c11 -Iinclude src/candriver.c src/usb_transport.c
 *       src/slcan_example.c src/diag_legacy.c test/hal_stubs.c
 *       test/test_strict_soll.c
 */
#include <stdio.h>
#include <string.h>
#include "cancase/candriver.h"
#include "cancase/slcan_example.h"

static int failures;      /* echte Testfehler (unerwartet)  */
static int soll_rot;      /* SOLL-Befunde (erlaubt, gemeldet) */

#define SOLL(cond, name) do { if (cond) \
    printf("ok:   %s\n", name); \
    else { soll_rot++; printf("ROT:  %s\n", name); } } while (0)
#define CHECK(cond, name) do { if (cond) \
    printf("ok:   %s\n", name); \
    else { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, name); } \
    } while (0)

/* Hilfsfunktion: produzieren die Produktionfsnormen exakt diese Zeile? */
static void t_format_exact_and_one_less(void)
{
    char out[32];
    /* std DLC 8: Benoetigte Groesse exakt */
    {   can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false,
                          .rtr = false,
                          .data = {0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA} };
        int need = slcan_format_rx(&f, out, sizeof out);   /* = 22 */
        CHECK(need == 22, "std DLC8: normale Groesse = 22");
        /* [SOLL] exakt passende Puffergroesse muss gehen; der
         * Produktionsstand verlangt 23 (eine Reserve zu viel). */
        {   char exact[22];
            SOLL(slcan_format_rx(&f, exact, 22) == 22,
                 "[SOLL] std DLC8: exakte Puffergroesse 22 ok");
        }
        /* ein Byte zu wenig muss kontrolliert scheitern */
        {   char less[21];
            CHECK(slcan_format_rx(&f, less, 21) == -1,
                  "std DLC8: 1 Byte zu wenig -> -1 (kein Overflow)");
        }
    }
    /* std DLC 0 */
    {   can_frame_t f = { .id = 0x123, .dlc = 0, .extended = false,
                          .rtr = false };
        char exact[6], less[5];
        CHECK(slcan_format_rx(&f, out, sizeof out) == 6,
              "std DLC0: Zeile = 6 (t1230\\r)");
        SOLL(slcan_format_rx(&f, exact, 6) == 6,
             "[SOLL] std DLC0: exakte Puffergroesse 6 ok");
        CHECK(slcan_format_rx(&f, less, 5) == -1,
              "std DLC0: 1 Byte zu wenig -> -1");
    }
    /* extended DLC 8: Benoetigt 1+8+1+16 = 26+1 = 27 */
    {   can_frame_t f = { .id = 0x1ABCDEF, .dlc = 8, .extended = true,
                          .rtr = false,
                          .data = {0xC9,0xC9,0xC9,0xC9,0xC9,0xC9,0xC9,0xC9} };
        char exact[27], less[26];
        CHECK(slcan_format_rx(&f, out, sizeof out) == 27,
              "ext DLC8: Zeile = 27");
        SOLL(slcan_format_rx(&f, exact, 27) == 27,
             "[SOLL] ext DLC8: exakte Puffergroesse 27 ok");
        CHECK(slcan_format_rx(&f, less, 26) == -1,
              "ext DLC8: 1 Byte zu wenig -> -1");
    }
    /* extended RTR: 1+8+1(dlc)+1(\r) = 11 — Produktion gibt das DLC-
     * Zeichen auch bei RTR aus (charakterisiert; slcan-Standard). */
    {   can_frame_t f = { .id = 0x1ABCDEF, .dlc = 2, .extended = true,
                          .rtr = true };
        char exact[11], less[10];
        char cmp_soll[11];
        CHECK(slcan_format_rx(&f, out, sizeof out) == 11,
              "ext RTR: Zeile = 11 (R01ABCDEF2\r)");
        {   char cmp[15];   /* Produktion verlangt 15 fuer 11 Byte (Befund) */
            int n = slcan_format_rx(&f, cmp, sizeof cmp);
            CHECK(n == 11 && memcmp(cmp, "R01ABCDEF2\r", 11) == 0,
                  "ext RTR: byte-exakt R01ABCDEF2\r (mit Produktions-Kapazitaet)");
        }
        SOLL(slcan_format_rx(&f, cmp_soll, 11) == 11,
             "[SOLL] ext RTR: exakte Puffergroesse 11 ok");
        CHECK(slcan_format_rx(&f, less, 10) == -1,
              "ext RTR: 1 Byte zu wenig -> -1");
    }
}

static void t_null_and_zero_cap(void)
{
    can_frame_t f = { .id = 0x100, .dlc = 0, .extended = false, .rtr = false };
    char out[16];
    CHECK(slcan_format_rx(NULL, out, (int)sizeof out) == -1,
          "format_rx(NULL-Frame) -> -1");
    CHECK(slcan_format_rx(&f, NULL, 16) == -1,
          "format_rx(NULL-Puffer) -> -1");
    CHECK(slcan_format_rx(&f, out, 0) == -1,
          "format_rx(Kapazitaet 0) -> -1");
    CHECK(slcan_format_rx(&f, out, -5) == -1,
          "format_rx(negative Kapazitaet) -> -1");
    /* Parser-Guards (Produktion) */
    CHECK(slcan_parse_tx(NULL, 4, &f) == -1, "parse_tx(NULL) -> -1");
    CHECK(slcan_parse_tx("t100", 4, NULL) == -1, "parse_tx(NULL-Frame) -> -1");
}

static void t_strict_garbage_tail(void)
{
    can_frame_t f = {0};
    /* [SOLL-STRENG] Angehaengter Garbage nach einer gueltigen Zeile muss
     * abgelehnt werden (Striktheit); der Produktionsstand IGNORIERT den
     * Rest (charakterisiert: Rueckgabe 21). Rot = Befund fuer einen
     * spaeteren Fix-Auftrag. */
    SOLL(slcan_parse_tx("t100855AA55AA55AA55AAFFFF", 26, &f) == -1,
         "[SOLL-STRENG] parse_tx lehnt Garbage nach gueltiger Zeile ab");
    /* Gegenprobe (charakterisiertes Ist-Verhalten, dokumentiert): */
    {   int rc = slcan_parse_tx("t100855AA55AA55AA55AAFF", 24, &f);
        printf("info: Ist-Verhalten Garbage-Tail: rc=%d\n", rc);
    }
}

int main(void)
{
    t_format_exact_and_one_less();
    t_null_and_zero_cap();
    t_strict_garbage_tail();
    printf("\n=== Zusammenfassung ===\n");
    printf("echte Fehler: %d, SOLL-ROT (Befunde): %d\n", failures, soll_rot);
    printf(failures ? "FAILURES: %d\n" : "PRODUKTIONS-ERWARTUNGEN ERFUELLT\n",
           failures);
    return failures ? 1 : 0;   /* SOLL-ROT ist kein Build-/Testfehler */
}
