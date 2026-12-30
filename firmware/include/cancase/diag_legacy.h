/* diag_legacy.c, Layer 3b: legacy diagnostic ops (not production).
 *
 * Contains the diagnostic paths ported from the bring-up era
 * (fw/main.c, v0.61..v0.73):
 *   op 0x44 hal_init_step ladder ({step, err}, minimal reply)
 *   op 0x45 engine register reads (read-only)
 *   op 0x52 SJA raw registers MOD/SR/IR/TXERR/RXERR
 *   op 0x6D minimal_tx_6d — OLD DIAGNOSTIC PATH (not production, see
 *           comment above the function)
 * These ops intentionally access engine/SJA/watchdog addresses directly
 * (that is their purpose as diagnostics). IR is the exception: because of
 * clear-on-read, every IR access here also goes through can_get_status().
 * The production path goes through candriver.h.
 */
#ifndef CANCASE_DIAG_LEGACY_H
#define CANCASE_DIAG_LEGACY_H

#include <stdint.h>

/* Executes exactly one diagnostic op when op is handled here.
 * Return value: 1 = handled (including reply), 0 = not handled here. */
int diag_legacy_op(uint16_t op, const uint8_t *cmd);

#endif /* CANCASE_DIAG_LEGACY_H */
