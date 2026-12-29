/* cancase-openfw, Layer 3: slcan example application.
 *
 * BEISPIEL-ANWENDUNG: nutzt ausschliesslich die oeffentlichen Schnittstellen
 *   - usb_transport.h (Bootcode-USB-Transport, kein BC_/ctx-Zugriff)
 *   - candriver.h     (CAN-Hardware-Schicht, keine SJA-Rohregister)
 * Enthaelt: Binaer-TX-Parsing, Diagnose-Replies, die Zuordnung der
 * Host-Kommandos (ops 0x33, 0x21, 0x25, 0x23, 0x46, 0x47, 0x48, 0x50), den
 * RX-Record-Umlauf und den Soft-Reboot (0x66). Legacy-Diagnose-Ops
 * (0x44, 0x45, 0x52, 0x6D) liegen in diag_legacy.c.
 *
 * Op-Semantiken historisch aus usb_backend_slcan.c uebernommen; seit
 * FW v0.8 ohne ASCII op 0x20, uebrige Ops unveraendert.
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

/* op 0x21 ab FW v0.20: Peek+ACK mit Request-ID. Das Kommando enthaelt
 * nach dem allgemeinen 8-B-Header 9 B Payload; der Reply hat einen
 * OP21-eigenen 9-B-Header und KEINEN 0x90-Transportheader. */
#define SLCAN_OP21_CMD_PAYLOAD_LEN  9u
#define SLCAN_OP21_REPLY_HDR_LEN    9u
#define SLCAN_OP21_MAX_RECORDS      16u
#define SLCAN_OP21_REPLY_MAX        (SLCAN_OP21_REPLY_HDR_LEN + \
                                     SLCAN_OP21_MAX_RECORDS * 20u)

/* op 0x46: 42 B Nutzdaten + 16 B Header = 58 B (ein USB-Chunk). */
#define SLCAN_DIAG_PAYLOAD_LEN 42u
#define SLCAN_DIAG_REPLY_LEN   (16u + SLCAN_DIAG_PAYLOAD_LEN)
int slcan_build_diag_reply(uint8_t *r, uint32_t cap);
int slcan_build_diag_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch);

/* op 0x48: letzter TX-Completion-Snapshot, 16 B Nutzdaten, RAM-only. */
#define SLCAN_TX_TRACE_PAYLOAD_LEN 16u
#define SLCAN_TX_TRACE_REPLY_LEN   (16u + SLCAN_TX_TRACE_PAYLOAD_LEN)
int slcan_build_tx_trace_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch);

/* Optionale Kanalbytes: 0x25 ab Payload-Offset 8, 0x46/0x48 ab Offset 0.
 * Fehlende Bytes bedeuten aus Kompatibilitaetsgruenden CAN_CH0. */
int slcan_config_channel(const uint8_t *payload, uint32_t pl2);
int slcan_diag_channel(const uint8_t *payload, uint32_t pl2);


/* ---- pure helpers (host-testbar) ----------------------------------------- */
/* op 0x23: feste 16 B, Byte 3 = Kanal 0/1, id u32 LE ab Byte 4,
 * data[8] ab Byte 8. Returns 16 verbrauchte Bytes oder -3 bei ungueltiger
 * Payload. */
#define SLCAN_BIN_TX_PAYLOAD_LEN 16u
int slcan_parse_bin_tx(const uint8_t *payload, uint32_t pl2, can_frame_t *f);

#endif /* CANCASE_SLCAN_EXAMPLE_H */
