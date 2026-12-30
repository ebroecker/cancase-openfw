/* Private command codecs, reply builders, and protocol constants. */
#ifndef CANCASE_OP_DISPATCH_INTERNAL_H
#define CANCASE_OP_DISPATCH_INTERNAL_H

#include "cancase/op_dispatch.h"

/* op 0x21 since FW v0.20: Peek+ACK with request ID. The command contains
 * 9 B of payload after the general 8-B header; the reply has an
 * OP21-specific 9-B header and NO 0x90 transport header. */
#define SLCAN_OP21_CMD_PAYLOAD_LEN  9u
#define SLCAN_OP21_REPLY_HDR_LEN    9u
#define SLCAN_OP21_MAX_RECORDS      16u
#define SLCAN_OP21_REPLY_MAX        (SLCAN_OP21_REPLY_HDR_LEN + \
                                     SLCAN_OP21_MAX_RECORDS * 20u)

/* op 0x46: 42 B payload + 16 B header = 58 B (one USB chunk). */
#define SLCAN_DIAG_PAYLOAD_LEN 42u
#define SLCAN_DIAG_REPLY_LEN   (16u + SLCAN_DIAG_PAYLOAD_LEN)
int slcan_build_diag_reply(uint8_t *r, uint32_t cap);
int slcan_build_diag_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch);

/* op 0x48: latest TX completion snapshot, 16 B payload, RAM-only. */
#define SLCAN_TX_TRACE_PAYLOAD_LEN 16u
#define SLCAN_TX_TRACE_REPLY_LEN   (16u + SLCAN_TX_TRACE_PAYLOAD_LEN)
int slcan_build_tx_trace_reply_ch(uint8_t *r, uint32_t cap, can_channel_t ch);

/* Optional channel bytes: 0x25 from payload offset 8, 0x46/0x48 from offset 0.
 * Missing bytes mean CAN_CH0 for compatibility reasons. */
int slcan_config_channel(const uint8_t *payload, uint32_t pl2);
int slcan_diag_channel(const uint8_t *payload, uint32_t pl2);

/* op 0x23: fixed 16 B, byte 3 = channel 0/1, id u32 LE from byte 4,
 * data[8] from byte 8. Returns 16 bytes consumed or -3 for invalid
 * payload. */
#define SLCAN_BIN_TX_PAYLOAD_LEN 16u
int slcan_parse_bin_tx(const uint8_t *payload, uint32_t pl2, can_frame_t *f);

#endif /* CANCASE_OP_DISPATCH_INTERNAL_H */
