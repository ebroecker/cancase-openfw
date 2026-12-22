/* cancase-openfw, Layer 3: slcan example application.
 *
 * BEISPIEL-ANWENDUNG: nutzt ausschliesslich die oeffentlichen Schnittstellen
 *   - usb_transport.h (Bootcode-USB-Transport, kein BC_/ctx-Zugriff)
 *   - candriver.h     (CAN-Hardware-Schicht, keine SJA-Rohregister)
 * Enthaelt: slcan-Parsing/-Formatierung, die Zuordnung der Host-Kommandos
 * (ops 0x33, 0x20, 0x21, 0x22, 0x23, 0x46, 0x47, 0x50), den RX-Record-Umlauf
 * und den Soft-Reboot (0x66). Legacy-Diagnose-Ops (0x44, 0x45, 0x52, 0x6D)
 * liegen in diag_legacy.c.
 *
 * Op-Semantiken 1:1 aus usb_backend_slcan.c (Stand 0177e0dc) uebernommen —
 * Refactoring ohne Verhaltensfix.
 */
#ifndef CANCASE_SLCAN_EXAMPLE_H
#define CANCASE_SLCAN_EXAMPLE_H

#include "usb_backend.h"

/* vtable (main.c verdrahtet dieses Backend in die Task-Tabelle). */
extern const usb_backend_t usb_backend_slcan;

/* Phase B: read-only diagnostics (served by op 0x46). main.c records the
 * init return values here BEFORE the backend starts, so a failed init is
 * visible to the host even if the channel stays dead. */
void usb_backend_diag_set_init(int hal_rc, uint8_t restore_err);
void usb_backend_diag_set_can_init(int rc);
void usb_backend_diag_set_can_init_ch(can_channel_t ch, int rc);

/* op 0x46: 42 B Nutzdaten + 16 B Header = 58 B (ein USB-Chunk). */
#define SLCAN_DIAG_PAYLOAD_LEN 42u
#define SLCAN_DIAG_REPLY_LEN   (16u + SLCAN_DIAG_PAYLOAD_LEN)
int slcan_build_diag_reply(uint8_t *r, uint32_t cap);
int slcan_build_diag_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch);

/* Optionale Kanalbytes: 0x22 ab Payload-Offset 8, 0x46 ab Offset 0.
 * Fehlende Bytes bedeuten aus Kompatibilitaetsgruenden CAN_CH0. */
int slcan_config_channel(const uint8_t *payload, uint32_t pl2);
int slcan_diag_channel(const uint8_t *payload, uint32_t pl2);


/* ---- pure helpers (host-testbar) ----------------------------------------- */
/* "t12381122334455667788" / "T000001238..." / "r123" / "R00000123"
 * -> can_frame_t. Returns consumed length incl. command char, or -1. */
int slcan_parse_tx(const char *cmd, int len, can_frame_t *f);

/* op 0x23: feste 16 B, Byte 3 = Kanal 0/1, id u32 LE ab Byte 4,
 * data[8] ab Byte 8. Returns 16 verbrauchte Bytes oder -3 bei ungueltiger
 * Payload. */
#define SLCAN_BIN_TX_PAYLOAD_LEN 16u
int slcan_parse_bin_tx(const uint8_t *payload, uint32_t pl2, can_frame_t *f);

/* can_frame_t -> slcan-Zeile inkl. '\r'. Rueckgabe: Laenge oder -1. */
int slcan_format_rx(const can_frame_t *f, char *out, int cap);

#endif /* CANCASE_SLCAN_EXAMPLE_H */
