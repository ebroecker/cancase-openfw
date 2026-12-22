/* Host-Unit-Tests gegen die neue usb_transport-Schnittstelle.
 * Abgedeckt: RX-Ring push/drain (FIFO-Reihenfolge), Ring-Vollstand
 * (Ueberschreiben des aeltesten), state(), reset(). Die BC_*-Primitiven
 * werden hier NICHT aufgerufen (nur linkbar gemacht).
 * gcc -std=c11 -Iinclude src/usb_transport.c test/test_usb_transport.c
 */
#include <stdio.h>
#include <string.h>
#include "cancase/usb_transport.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

int main(void)
{
    uint8_t rec[USB_TRANSPORT_RXQ_REC];
    uint8_t out[USB_TRANSPORT_RXQ_N * USB_TRANSPORT_RXQ_REC];
    uint8_t h, t, u;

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
    int n = usb_transport_rxq_drain(out, USB_TRANSPORT_RXQ_N);
    CHECK(n == 3);
    for (int k = 0; k < 3; k++) CHECK(out[k * USB_TRANSPORT_RXQ_REC] == k);
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0 && h == t);

    /* Vollstand (charakterisiertes Legacy-Verhalten, 1:1 aus dem alten
     * slc_on_rx uebernommen): Head-Write + Tail-Advance bei Vollstand ->
     * max. USB_TRANSPORT_RXQ_N - 1 Records nutzbar (ein wasted Slot). */
    for (unsigned k = 0; k < USB_TRANSPORT_RXQ_N + 2u; k++) {
        memset(rec, 0, sizeof rec);
        rec[0] = (uint8_t)k;
        usb_transport_rxq_push(rec);
    }
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == USB_TRANSPORT_RXQ_N - 1);
    n = usb_transport_rxq_drain(out, USB_TRANSPORT_RXQ_N);
    CHECK(n == USB_TRANSPORT_RXQ_N - 1);
    /* aelteste drei (0,1,2) fallen raus -> erste Ausgabe ist 3 */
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

    /* reset leert */
    usb_transport_rxq_reset();
    usb_transport_rxq_state(&h, &t, &u);
    CHECK(u == 0);

    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
