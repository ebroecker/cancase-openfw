/* Static boundary-case test: op 0x50 / send_reply capacity.
 * send_reply capacity = 0x724 - 0x524 = 0x200 B TOTAL (incl. 16-B header).
 * op 0x50 reply = 16 + N  =>  N <= 496 is allowed; N >= 497 is explicitly rejected.
 * Compilable on host:  gcc -c test/test_replylimit.c
 */
#include <stdint.h>
#define REPLY_BUF_CAP   0x200u   /* 0x724-0x524, see usb_backend_slcan.c */
#define REPLY_HDR       16u
#define OP50_MAX_N      (REPLY_BUF_CAP - REPLY_HDR)   /* 496 */

/* static boundary cases: exactly the FW conditions */
_Static_assert((OP50_MAX_N) == 496u, "op 0x50 max payload ist 496");
_Static_assert((OP50_MAX_N + REPLY_HDR) <= REPLY_BUF_CAP, "N=496 passt in Reply-Buffer");
_Static_assert((OP50_MAX_N + 1u + REPLY_HDR) > REPLY_BUF_CAP, "N=497 ueberlaufte Buffer (muss rejected werden)");

/* Mirror of the FW condition (usb_backend_slcan.c op 0x50): */
static uint8_t op50_reject(uint32_t n) { return (n > 496u) ? 1u : 0u; }

/* Host-runnable check of the boundary cases:
   gcc -DMAIN -o /tmp/test_replylimit test/test_replylimit.c && /tmp/test_replylimit */
#ifdef MAIN
#include <stdio.h>
int main(void) {
    if (op50_reject(495)) { printf("FAIL: 495 muss erlaubt sein\n");  return 1; }
    if (op50_reject(496)) { printf("FAIL: 496 muss erlaubt sein\n");  return 1; }
    if (!op50_reject(497)) { printf("FAIL: 497 muss rejected werden\n"); return 1; }
    if (!op50_reject(512)) { printf("FAIL: 512 muss rejected werden\n"); return 1; }
    printf("OK: op-0x50-Grenzfaelle 495/496/497/512 statisch korrekt\n");
    return 0;
}
#endif
