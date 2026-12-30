/* cancase-openfw, Layer 1: bootcode USB transport (device side).
 *
 * Wraps ALL bootcode primitives and context addresses:
 *   BC_RECV   (0x0101491C): non-blocking host->dev fetch, 0 = command
 *   BC_SEND   (0x010146D8): dev->host reply (ctx buffer + length)
 *   ctx()      = REG32(0x0000A380) + 0x48; cmd at ctx+0x24
 *   reply hdr  = 16 B {u16 0x90, u16 status, u32 op, u32 addr, u32 len}
 *
 * This layer knows NO CAN registers and NO protocol-specific commands.
 * It provides the op handler (e.g. op_dispatch.c) with:
 *   usb_transport_poll()      Service call per main-loop iteration:
 *                             drains pending reply chunks and
 *                             fetches a pending host command into the
 *                             internal buffer. Return = length (0 = none).
 *   usb_transport_receive()   copies the polled command out.
 *   usb_transport_cmd()       pointer to the internal command buffer
 *                             (0x24 layout, as proven by the bootcode).
 *   usb_transport_send()      queue a reply (16-B header included,
 *                             chunking + drain gate like the bootcode).
 *   usb_transport_reply_hdr() set a 16-B reply header.
 *   usb_transport_diag_ctx()  RAM-only diagnostic fields (op 0x47).
 *   usb_transport_rxq_push()  place a 20-B record in the RX ring
 *                             (layout determined by the caller).
 *   usb_transport_rxq_drain() drain the ring (legacy/test, FIFO).
 *   usb_transport_rxq_peek()  copy records, tail unchanged.
 *   usb_transport_rxq_commit() advance tail only after a matching host ACK.
 *
 * Chunking, drain-gate pause and capacity remain unchanged. Since
 * v0.15 an active reply is drained in a bounded manner before a new command
 * is fetched.
 */
#ifndef CANCASE_USB_TRANSPORT_H
#define CANCASE_USB_TRANSPORT_H

#include <stdint.h>

#define USB_TRANSPORT_CMD_MAX   64u    /* bootcode command buffer */
#define USB_TRANSPORT_REPLY_MAX 512u   /* ctx capacity 0x724-0x524 */
#define USB_TRANSPORT_DRAIN_MAX 7u     /* max. 416-B-Reply = 7 Chunks */
#define USB_TRANSPORT_HDR       16u
#define USB_TRANSPORT_RXQ_N     16u    /* RX records (ring, 15 usable;
                                        overwrite-oldest except during an open
                                        peek stage, then drop-newest) */
#define USB_TRANSPORT_RXQ_REC   20u    /* bytes per record (layout: caller) */

/* Service call: drain the active reply in a bounded manner and only then
 * fetch a host command if any. Return: command length, 0 = none. */
int  usb_transport_poll(void);

/* Copy the polled command to buf (cap >= length from poll()).
 * Return: length or -1 if cap is too small / no command. */
int  usb_transport_receive(uint8_t *buf, int cap);

/* Internal command buffer (use read-only; layout ctx+0x24). */
const uint8_t *usb_transport_cmd(void);

/* Reply to the host: data is THE COMPLETE reply incl. 16-B header.
 * len == 0 or > 512 is silently discarded (characterized behavior
 * of revision 0177e0dc; op handlers must validate themselves). */
void usb_transport_send(const uint8_t *data, uint32_t len);

/* 16-B reply header: {u16 0x90, u16 status, u32 op, u32 addr, u32 len}. */
void usb_transport_reply_hdr(uint8_t *r, uint32_t op, uint32_t addr,
                             uint32_t len);

/* RAM-only diagnostics (op 0x47, see op_dispatch.c for field meanings):
 * out[0..3] ctx, [4..7] @ctx+0x000, [8..11] @ctx+0x004,
 * [12..15] @ctx+0x724, [16..19] @ctx+0x728, [20..23] @ctx+0x72c. */
void usb_transport_diag_ctx(uint8_t out[24]);

/* RX ring (callback context pushes, op handler drains). Records are
 * USB_TRANSPORT_RXQ_REC bytes, layout determined by the caller. */
void usb_transport_rxq_push(const uint8_t *rec);
/* Drains up to max_rec records into out (REC bytes each); returns count.
 * Now only for legacy/unit tests: OP 0x21 uses peek+commit. */
int  usb_transport_rxq_drain(uint8_t *out, int max_rec);
/* Copies up to max_rec records from tail without changing tail or head. */
int  usb_transport_rxq_peek(uint8_t *out, int max_rec);
/* Advances tail by exactly n records (n is limited to the occupancy).
 * May only be called after an ACK matching the staging. */
void usb_transport_rxq_commit(int n);
/* Empty the ring (backend init). */
void usb_transport_rxq_reset(void);
/* Ring occupancy: head, tail, used (for op 0x46/0x47 diagnostics). */
void usb_transport_rxq_state(uint8_t *head, uint8_t *tail, uint8_t *used);

/* Bootcode fallback for unknown ops (BC_DISPATCH, bootcode decides). */
void usb_transport_dispatch_default(const uint8_t *cmd);

#endif /* CANCASE_USB_TRANSPORT_H */
