/* diag_legacy.c, Layer 3b: Legacy-Diagnose-Ops (nicht produktiv).
 *
 * Enthaelt die aus der Bring-up-Ara (fw/main.c, v0.61..v0.73) portierten
 * Diagnosepfade:
 *   op 0x44 hal_init_step-Ladder ({step, err}, minimales Reply)
 *   op 0x45 Engine-Register-Reads (read-only)
 *   op 0x52 SJA-Rohregister MOD/SR/IR/TXERR/RXERR
 *   op 0x6D minimal_tx_6d — ALTER DIAGNOSEPFAD (nicht produktiv, siehe
 *           Kommentar ueber der Funktion)
 * Diese Ops greifen bewusst direkt auf Engine-/SJA-/Watchdog-Adressen zu
 * (das ist ihr Zweck als Diagnose). IR ist die Ausnahme: wegen
 * clear-on-read geht auch hier jeder IR-Zugriff ueber can_get_status().
 * Der produktive Pfad laeuft ueber candriver.h.
 */
#ifndef CANCASE_DIAG_LEGACY_H
#define CANCASE_DIAG_LEGACY_H

#include <stdint.h>

/* Fuehrt genau einen Diagnose-Op aus, sofern op zustaendig ist.
 * Rueckgabe 1 = behandelt (Reply inklusive), 0 = nicht zustaendig. */
int diag_legacy_op(uint16_t op, const uint8_t *cmd);

#endif /* CANCASE_DIAG_LEGACY_H */
