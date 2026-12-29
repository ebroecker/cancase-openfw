/* cancase-openfw, Layer 1: bootcode USB transport (device side).
 *
 * Kapselt ALLE Bootcode-Primitiven und Context-Adressen:
 *   BC_RECV   (0x0101491C): non-blocking host->dev fetch, 0 = command
 *   BC_SEND   (0x010146D8): dev->host reply (ctx buffer + length)
 *   ctx()      = REG32(0x0000A380) + 0x48; cmd at ctx+0x24
 *   reply hdr  = 16 B {u16 0x90, u16 status, u32 op, u32 addr, u32 len}
 *
 * Diese Schicht kennt KEINE CAN-Register und KEINE slcan-Kommandos.
 * Sie stellt dem Op-Handler (z. B. op_dispatch.c) zur Verfuegung:
 *   usb_transport_poll()      Service-Ruf je Main-Loop-Iteration:
 *                             entlaedt ausstehende Reply-Chunks und
 *                             holt ein pending Host-Kommando in den
 *                             internen Puffer. Rueckgabe = Laenge (0 = keins).
 *   usb_transport_receive()   kopiert das gepollte Kommando heraus.
 *   usb_transport_cmd()       Zeiger auf den internen Kommandopuffer
 *                             (0x24-Layout, wie vom Bootcode belegt).
 *   usb_transport_send()      Reply einreihen (16-B-Header inklusive,
 *                             Chunking + Drain-Gate wie der Bootcode).
 *   usb_transport_reply_hdr() 16-B-Reply-Header setzen.
 *   usb_transport_diag_ctx()  RAM-only Diagnosefelder (op 0x47).
 *   usb_transport_rxq_push()  20-B-Record in den RX-Ring stellen
 *                             (Layout bestimmt der Aufrufer).
 *   usb_transport_rxq_drain() Ring entleeren (Legacy/Test, FIFO).
 *   usb_transport_rxq_peek()  Records kopieren, Tail unveraendert.
 *   usb_transport_rxq_commit() Tail erst nach passendem Host-ACK vorruecken.
 *
 * Chunking, Drain-Gate-Pause und Kapazitaet bleiben unveraendert. Seit
 * v0.15 wird ein aktiver Reply bounded entleert, bevor ein neues Kommando
 * abgerufen wird.
 */
#ifndef CANCASE_USB_TRANSPORT_H
#define CANCASE_USB_TRANSPORT_H

#include <stdint.h>

#define USB_TRANSPORT_CMD_MAX   64u    /* Bootcode-Kommandopuffer */
#define USB_TRANSPORT_REPLY_MAX 512u   /* ctx-Kapazitaet 0x724-0x524 */
#define USB_TRANSPORT_DRAIN_MAX 7u     /* max. 416-B-Reply = 7 Chunks */
#define USB_TRANSPORT_HDR       16u
#define USB_TRANSPORT_RXQ_N     16u    /* RX-Records (Ring, 15 nutzbar;
                                        overwrite-oldest ausser bei offenem
                                        Peek-Stage, dann Drop-neuester) */
#define USB_TRANSPORT_RXQ_REC   20u    /* Bytes je Record (Layout: Aufrufer) */

/* Service-Ruf: aktiven Reply bounded entleeren und erst danach ggf. ein
 * Host-Kommando holen. Rueckgabe: Laenge des Kommandos, 0 = keins. */
int  usb_transport_poll(void);

/* Gepolltes Kommando nach buf kopieren (cap >= Laenge von poll()).
 * Rueckgabe: Laenge oder -1 bei cap zu klein / kein Kommando. */
int  usb_transport_receive(uint8_t *buf, int cap);

/* Interner Kommandopuffer (nur lesend verwenden; Layout ctx+0x24). */
const uint8_t *usb_transport_cmd(void);

/* Reply an den Host: data ist DER KOMPLETTE Reply inkl. 16-B-Header.
 * len == 0 oder > 512 wird still verworfen (charakterisiertes Verhalten
 * des Standes 0177e0dc; op-Handler muessen selbst validieren). */
void usb_transport_send(const uint8_t *data, uint32_t len);

/* 16-B-Reply-Header: {u16 0x90, u16 status, u32 op, u32 addr, u32 len}. */
void usb_transport_reply_hdr(uint8_t *r, uint32_t op, uint32_t addr,
                             uint32_t len);

/* RAM-only Diagnose (op 0x47, Feldbedeutungen siehe op_dispatch.c):
 * out[0..3] ctx, [4..7] @ctx+0x000, [8..11] @ctx+0x004,
 * [12..15] @ctx+0x724, [16..19] @ctx+0x728, [20..23] @ctx+0x72c. */
void usb_transport_diag_ctx(uint8_t out[24]);

/* RX-Ring (Callback-Kontext pusht, Op-Handler draint). Records sind
 * USB_TRANSPORT_RXQ_REC Bytes, Layout bestimmt der Aufrufer. */
void usb_transport_rxq_push(const uint8_t *rec);
/* Draint bis zu max_rec Records in out (je REC Bytes); Rueckgabe Anzahl.
 * Nur noch fuer Legacy-/Unit-Tests: OP 0x21 verwendet Peek+Commit. */
int  usb_transport_rxq_drain(uint8_t *out, int max_rec);
/* Kopiert bis zu max_rec Records ab Tail, ohne Tail oder Head zu aendern. */
int  usb_transport_rxq_peek(uint8_t *out, int max_rec);
/* Rueckt den Tail um genau n Records vor (n wird auf die Belegung begrenzt).
 * Darf ausschliesslich nach einem zum Staging passenden ACK aufgerufen werden. */
void usb_transport_rxq_commit(int n);
/* Ring leeren (Backend-Init). */
void usb_transport_rxq_reset(void);
/* Ring-Belegung: head, tail, used (fuer op 0x46/0x47-Diagnose). */
void usb_transport_rxq_state(uint8_t *head, uint8_t *tail, uint8_t *used);

/* Bootcode-Fallback fuer unbekannte Ops (BC_DISPATCH, Bootcode entscheidet). */
void usb_transport_dispatch_default(const uint8_t *cmd);

#endif /* CANCASE_USB_TRANSPORT_H */
