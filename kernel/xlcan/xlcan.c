// SPDX-License-Identifier: GPL-2.0
/*
 * xlcan.c - SocketCAN netdev driver for the CANcase XL under openfw.
 *
 * PROTOCOL BASIS (proven; sources: v0.2 firmware op_dispatch.c +
 * usb_transport.c, bridge cancase_slcan.py/cancase_usb.py, E2E-GREEN):
 * The firmware speaks a binary command/reply protocol over bulk
 * (EP 0x01 OUT / 0x81 IN), NOT over EP0 OUT data stages (GS-USB
 * axis: 6/7, engine limit, six-leg proof 2026-12-21).
 *
 *   Command: { u16 op LE, u16 0, u32 plen LE, payload }
 *   Reply   : 16 B header { 0x90, u8 0, u8 status, u8 pad,
 *              u16 op LE, u16 pad, u32 addr LE, u32 len LE } + len B
 *              payload, in <= 64 B USB packets (BC_SEND chunks with
 *              drain-gate pacing ~0.3 ms).
 *
 *   op 0x33 identification, 0x23 binary TX (16 B payload), 0x21 RX poll
 *   (20 B records), 0x25 configuration (9 B including channel), 0x46 diagnostics
 *   (42 B including channel query). Minimum protocol: FW >= 0.20.
 *   Exception OP 0x21 since v0.20: 9 B reply header {u16 0x00A1, u16 errcode,
 *   u32 request_id, u8 n} instead of the generic 16 B 0x90 header.
 *
 * DESIGN RULES (project record):
 *   - NO set_configuration (wedges the device; FW runs in config 2,
 *     the boot code in config 1 - both are GATE, not a setting).
 *   - NO op 0x66 / 0x10-0x66 (soft reboot = WD reset = RAM image gone).
 *   - Bind ONLY if active USB config == 2 AND op 0x33 identification
 *     contains "openfw" AND the version is >= 0.20. Otherwise -ENODEV
 *     (boot code belongs to fwloader; same VID/PID for both).
 *   - Bulk wedge is the known failure mode: transport resync with
 *     drain phase, never continue writing blindly. Recovery: replug
 *     (boot code) + reflash, or cold boot.
 *
 * v0.1 (2026-12-21): one KAN_CH0 netdev, polling operation via one
 * kthread, zero firmware changes.
 *
 * v0.2 (2026-12-22): bus-off recovery + state/berr reporting (M2+M3).
 *   - Bus-off delta now calls can_bus_off(): netdev enters
 *     BUS_OFF, TX queue stops, restart_ms/restart (netlink) take effect.
 *   - op 0x22 flags bit 1 = bus-off policy (FW >= v0.3): 0 = NOTIFY
 *     (host decides), 1 = AUTO (FW default). Driver requests NOTIFY;
 *     old FW ignores the bit (remains AUTO).
 *   - do_get_berr_counter (SJA1000 TXERR/RXERR, FW >= v0.3 via 0x46
 *     payload [26]/[27], length gate) + counter-based
 *     do_get_state (96/127 thresholds from the CAN spec).
 *
 * v0.3 (M4): FW >= v0.4 additionally provides ECC/ALC and error counters
 * in 0x46[28..41]. Deltas are reported as SocketCAN error frames
 * (bus error, arbitration lost, overrun, and warning/passive).
 *
 * v0.4 (M4b): FW >= v0.5 offers LOOPBACK and 3_SAMPLES via op 0x22
 * flags bits 2/3. Loopback echoes then arrive via the FW RX path;
 * the driver-side TX echo is suppressed, while CAN core local loopback
 * remains unaffected. SAM is rejected above 500 kbit/s.
 *
 * v0.5 (M5): FW >= v0.6 gets compact binary TX via op 0x23
 * (16 B payload). Older FW remains on the unchanged ASCII path
 * op 0x20; reply status, pacing, and transport retry are shared.
 *
 * v0.6 (M5-URB): only the 0x21 RX round trip uses two preallocated
 * URBs and completion waits. All other ops remain synchronous; the FW
 * still sends exclusively replies to commands, no push.
 *
 * v0.7 (M5-CH1): two netdevs on one USB instance, channel byte in
 * 0x22/0x23/0x46 and channel-specific diagnostics (FW >= 0.7).
 *
 * v0.8 (M5-ltick): software RX timestamps from the shared FW ltick.
 *
 * v0.9 (M6): hard minimum FW >= 0.8; ASCII op 0x20 and all
 * compatibility branches removed. Always two channels, binary TX, and
 * the fixed 42 B diagnostic layout.
 *
 * v0.10: check reply headers fail-closed (both marker bytes, op echo,
 * declared and actual length) and no longer treat incomplete replies
 * as success. Pace TX with a 25 ms minimum spacing per channel,
 * without sleeping under cmd_lock; the RX path remains unthrottled.
 *
 * v0.13: config op 0x22 -> 0x25, FW minimum v0.14. 0x22 is reserved
 * and must not be sent as a host command.
 *
 * v0.14: berr snapshot logic and explicit start/stop chain consolidated
 * with config op 0x25.
 *
 * v0.15: only the config op 0x25 reply read waits 500 ms for the
 * response after re-init; all other op timeouts remain unchanged.
 *
 * v0.16: Option B — no driver-side TX echo. CAN core local loopback
 * remains SocketCAN standard; an FW RX echo is added only with HW loopback ON
 * (ON=2x, OFF=1x). IFF_ECHO deliberately remains disabled.
 *
 * v0.20: OP 0x21 exclusively with FW >= 0.20 as peek+ACK. New 9 B
 * payload and dedicated 9 B reply header with request_id; bounded retry on
 * got=0, ACK only after complete record processing.
 */

#include <linux/module.h>
#include <linux/completion.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/usb.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/can.h>
#include <linux/can/dev.h>
#include <linux/can/skb.h>
#include <linux/can/error.h>
#include <linux/can/netlink.h>
#include <linux/kthread.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/units.h>
#include <asm/div64.h>

MODULE_AUTHOR("Eduard Broecker");
MODULE_DESCRIPTION("CANcase XL SocketCAN driver for openfw firmware");
MODULE_LICENSE("GPL");
MODULE_VERSION("0.20");

/* ---- USB / protocol constants (proven facts) -------------------- */
#define XLCAN_VID			0x1248
#define XLCAN_PID			0x1001
#define XLCAN_EP_OUT			0x01
#define XLCAN_EP_IN			0x81
#define XLCAN_CFG_REQUIRED		2	/* FW runs in config 2	*/
#define XLCAN_IFACE			0

#define XLCAN_IDENT_PREFIX		"openfw cancase-openfw"
#define XLCAN_IDENT_PREFIX_LEN		21

#define XLCAN_CMD_HDR			8	/* op u16, 0 u16, plen u32	*/
#define XLCAN_REPLY_HDR			16	/* 0x90 marker header		*/
#define XLCAN_REPLY_MAGIC		0x90
#define XLCAN_CHUNK			64	/* BC_SEND chunk (FPGA FIFO)	*/
#define XLCAN_REPLY_CAP			512	/* FW send_reply capacity	*/
#define XLCAN_IO_TIMEOUT_MS		50	/* per individual read/write	*/
#define XLCAN_CONFIG_REPLY_TMO_MS	500	/* only 0x25: reply after re-init */
#define XLCAN_REPLY_BUDGET_MS		500	/* budget per command		*/
#define XLCAN_RESYNC_IDLE_MS		30	/* drain: 2x idle reads	*/
/* OP 0x21 has replied immediately even for an empty ring since v0.20.
 * The short timeout applies only to a reply that is actually missing;
 * got=0 is retried a bounded number of times with a fresh request ID. */
#define XLCAN_RX_POLL_TMO_MS		20
#define XLCAN_RX_RETRY_MAX		3
#define XLCAN_RX_RETRY_BACKOFF_MS	2
#define XLCAN_RX_TRAILING_TMO_MS	1
/* Idle backoff cap (fix v0.1m, D5 rerun: 1 frame in the burst-start
 * transition, backoff was 50 ms). The FW ring holds only 80 ms of
 * traffic @200 fps; idle detection latency must not be at the mercy of
 * the backoff. Cap 10 ms: cycle = 10 ms sleep +
 * 20 ms empty-poll timeout, worst-case backlog ~6 frames < 16 slots. */
#define XLCAN_IDLE_WAKE_CAP_MS	10

/* Firmware ops (op_dispatch.c) */
#define XLCAN_OP_IDENT			0x33
#define XLCAN_OP_RX_POLL		0x21
#define XLCAN_OP_CONFIG			0x25
#define XLCAN_OP_TX_BIN			0x23
#define XLCAN_OP_DIAG			0x46

#define XLCAN_CMD_PAYLOAD_MAX		16	/* largest op: 0x23 TX */
#define XLCAN_TX_BIN_LEN		16	/* op 0x23: fixed payload	*/
#define XLCAN_OP21_CMD_PAYLOAD_LEN	9	/* request_id, ack_id, max_records */
#define XLCAN_OP21_REPLY_HDR		9	/* op|0x80, errcode, request_id, n */
#define XLCAN_OP21_REPLY_MAGIC		0x00A1
#define XLCAN_REC_LEN			20	/* RX record (FW rxq)		*/
#define XLCAN_RXQ_SLOTS			16	/* FW ring, max_records max. 16	*/
#define XLCAN_DIAG_LEN			42	/* op 0x46 payload from FW 0.8 */
#define XLCAN_DIAG_TXERR		26
#define XLCAN_DIAG_RXERR		27
#define XLCAN_DIAG_LAST_ECC		28
#define XLCAN_DIAG_LAST_ALC		29
#define XLCAN_DIAG_BUS_ERROR_COUNT	30
#define XLCAN_DIAG_ARB_LOST_COUNT	34
#define XLCAN_DIAG_OVERRUN_COUNT	38

/* op 0x46 payload layout (op_dispatch.c, byte-stable) */
#define XLCAN_DIAG_ERR			3	/* CAN_ERR_ACTIVE/PASSIVE/BUSOFF */
#define XLCAN_DIAG_TXCNT		4
#define XLCAN_DIAG_RXCNT		8
#define XLCAN_DIAG_BUSOFFCNT		12
#define XLCAN_DIAG_RING			16	/* [16]=h [17]=t [18]=used	*/
#define XLCAN_DIAG_LAST_TXRC		19
#define XLCAN_DIAG_FW_STATE		24	/* lifecycle, unchanged echo */

/* FW CAN state: state=4 proven with a green running E2E
 * chain. The enum is in candriver.h (outside the driver);
 * it is informational only here - the counters are the reliable basis. */
#define XLCAN_FW_STATE_OPERATIONAL	4

/* FW sentinel in op 0x46 last_tx_rc: -1000 = "no TX run yet"
 * (FW initial value), NOT an error. */
#define XLCAN_FW_TXRC_NOTRUN		(-1000)

/* Worker timing */
#define XLCAN_POLL_FAST_MS		2	/* traffic/queue not empty	*/
#define XLCAN_POLL_IDLE_MS		50	/* idle: exponential up to here	*/
#define XLCAN_DIAG_INTERVAL_MS		1000	/* 0x46 status cycle		*/
#define XLCAN_TX_PER_CYCLE		16
#define XLCAN_TX_PACING_MS		25	/* FW completion + reserve	*/
#define XLCAN_TXQ_MAX			64	/* software-side TX queue	*/
/* Conservative frame bit length for TX pacing (classic, worst case
 * with stuffing estimate): ~130 bits. */
#define XLCAN_TX_FRAME_BITS		130

/* Software RX timestamps from FW ltick (~1330 Hz, no HW clock).
 * The EMA and plausibility band limit outliers; 100 ms minimum
 * spacing prevents rate updates within a burst. */
#define XLCAN_LTICK_DEFAULT_HZ		1330
#define XLCAN_LTICK_NS_MIN		625000
#define XLCAN_LTICK_NS_MAX		1250000
#define XLCAN_LTICK_RATE_MIN_NS		(100 * NSEC_PER_MSEC)
#define XLCAN_LTICK_EMA_SHIFT		3	/* new = 7/8 old + 1/8 sample */

static uint fast_poll_ms = 2;
static uint idle_poll_ms = 50;
static uint diag_interval_ms = 1000;
module_param(fast_poll_ms, uint, 0644);
MODULE_PARM_DESC(fast_poll_ms, "Worker-Pollintervall bei Verkehr (ms)");
module_param(idle_poll_ms, uint, 0644);
MODULE_PARM_DESC(idle_poll_ms, "Worker-Pollintervall im Leerlauf (ms)");
module_param(diag_interval_ms, uint, 0644);
MODULE_PARM_DESC(diag_interval_ms, "0x46-Diagnosezyklus (ms)");
static bool ltick_ts = true;
module_param(ltick_ts, bool, 0644);
MODULE_PARM_DESC(ltick_ts, "RX-SKB-Zeitstempel aus FW-ltick korrelieren (A/B: 0)");

struct xlcan_priv;

/* One USB instance for both channels: one bulk endpoint set, one lock,
 * one worker, and exactly two preallocated RX URBs. */
struct xlcan_usb {
	struct usb_device	*udev;
	struct usb_interface	*intf;
	struct mutex		cmd_lock;
	/* Protects worker/disconnecting against netdev ops and disconnect. */
	struct mutex		worker_lock;
	bool			disconnecting;

	/* DMA-safe transfer buffers: usb_bulk_msg forbids stack buffers
 * (Kernel 7.0: "transfer buffer is on stack" WARN + -EAGAIN). The
 * USB structure resides in the heap (kzalloc); all uses run under
 * cmd_lock. */
	u8			cmd_buf[XLCAN_CMD_HDR + XLCAN_CMD_PAYLOAD_MAX];
	u8			reply_buf[XLCAN_REPLY_CAP];
	u8			drain_buf[XLCAN_REPLY_CAP]; /* no 64 B EOVERFLOW */
	struct task_struct	*worker;

	/* Only 0x21: two reusable URBs. The buffers remain in this heap
 * structure; the callback writes only status and complete(),
 * never skb/netif_rx/logging. */
	struct urb		*rx_cmd_urb;
	struct urb		*rx_reply_urb;
	struct completion	rx_done;
	int			rx_urb_error;
	u32			rx_urb_submitted;
	u32			rx_urb_timeouts;
	u32			rx_foreign_ch;

	/* OP 0x21 peek+ACK, exclusively under cmd_lock. Each OUT
 * submission gets a fresh ID (0 is reserved). Last complete is set
 * only after complete record processing and is used by the next OUT
 * as ack_request_id. */
	u32			rx_next_request_id;
	u32			rx_outstanding_id;
	u32			rx_last_complete_id;
	u32			rx_retry_count;
	bool			rx_outstanding;
	bool			rx_last_complete_valid;

	/* Replica of the ONE unACKed FW stage. After a partial
 * delivery failure, identical records are deduplicated using all 20 B;
 * only when every record has been delivered may the
 * next OUT ACK. */
	u8			rx_retry_records[XLCAN_RXQ_SLOTS][XLCAN_REC_LEN];
	u8			rx_retry_delivered[XLCAN_RXQ_SLOTS];
	u8			rx_retry_n;
	bool			rx_retry_valid;

	/* ONE FW ltick for both channels. All fields are used only by the
 * RX worker under cmd_lock; t_ref_ns is CLOCK_REALTIME. */
	u32			ltick_ref;
	ktime_t			t_ref_ns;
	u32			tick_ns_est;
	u64			ltick_resyncs;
	bool			ltick_valid;

	/* Transport resync (m-wedge memory: drain first, then restart) */
	bool			need_drain;

	struct xlcan_priv	*channels[2];
	unsigned int		num_channels;
};

/* Per netdev, only channel-specific state. can MUST remain first so that
 * netdev_priv() continues to point to xlcan_priv. */
struct xlcan_priv {
	struct can_priv		can;		/* MUST be first: netdev_priv	*/
	struct xlcan_usb	*usb;
	struct net_device	*netdev;
	u8			ch;
	struct sk_buff_head	txq;

	/* FW counter mirror (delta-based, see xlcan_diag_apply) */
	u32			fw_tx, fw_rx, fw_busoff;
	u32			fw_bus_error, fw_arb_lost, fw_overrun;
	bool			fw_seen;
	bool			fw_v4_seen;
	u8			fw_txerr, fw_rxerr;
	u8			fw_tx_level, fw_rx_level;
	bool			fw_berr_seen;
	s32			fw_last_txrc;
	u32			delivered_since_diag;
	unsigned long		next_diag;

	u32			cur_bitrate;
	bool			channel_up;	/* op 0x25 completed		*/
	unsigned long		next_tx;	/* earliest next 0x23	*/

	/* Latest live snapshot from the 1 s diag poller, for display only.
 * No acceptance criterion may rely on this cache without an age check.
 * No on-demand 0x46 sync in the getters: their
 * context can be atomic (restart worker/network paths); URB sync
 * and sleep are forbidden there. diag_seq protects related
 * fields from mixed old/new readers. */
	enum can_state		diag_state;
	bool			diag_valid;
	seqcount_t		diag_seq;
};


/* ---- Protocol primitives ---------------------------------------------- */

static int xlcan_cmd_send(struct xlcan_priv *priv, u16 op,
			  const void *payload, int plen)
{
	int actual, ret;

	if (plen > XLCAN_CMD_PAYLOAD_MAX)
		return -EMSGSIZE;
	put_unaligned_le16(op, &priv->usb->cmd_buf[0]);
	put_unaligned_le16(0, &priv->usb->cmd_buf[2]);
	put_unaligned_le32((u32)plen, &priv->usb->cmd_buf[4]);
	if (plen)
		memcpy(&priv->usb->cmd_buf[XLCAN_CMD_HDR], payload, plen);

	ret = usb_bulk_msg(priv->usb->udev,
			   usb_sndbulkpipe(priv->usb->udev, XLCAN_EP_OUT),
			   priv->usb->cmd_buf, XLCAN_CMD_HDR + plen, &actual,
			   XLCAN_IO_TIMEOUT_MS);
	if (ret)
		return ret;
	if (actual != XLCAN_CMD_HDR + plen)
		return -EIO;
	return 0;
}

/* Check reply headers identically for synchronous and asynchronous transfers.
 * 1 = complete, 0 = still incomplete, -EPROTO = desync. On every
 * header/length violation, drain the endpoint before the next command;
 * never accept foreign or incomplete bytes as a reply. */
static int xlcan_reply_check(struct xlcan_priv *priv, u16 op,
			     const u8 *buf, int got, int cap)
{
	u32 len;

	if (got < XLCAN_REPLY_HDR)
		return 0;
	if (buf[0] != XLCAN_REPLY_MAGIC || buf[1] != 0) {
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Desync (Marker %02X %02X statt 90 00), Resync\n",
			buf[0], buf[1]);
		goto desync;
	}
	if (get_unaligned_le16(&buf[4]) != op) {
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Op-Mismatch (0x%04X statt 0x%04X), Resync\n",
			get_unaligned_le16(&buf[4]), op);
		goto desync;
	}
	len = get_unaligned_le32(&buf[12]);
	if (len > (u32)(cap - XLCAN_REPLY_HDR)) {
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Reply-Laenge %u ueber Restkapazitaet %d, Resync\n",
			len, cap - XLCAN_REPLY_HDR);
		goto desync;
	}
	return got >= XLCAN_REPLY_HDR + (int)len ? 1 : 0;

desync:
	priv->usb->need_drain = true;
	return -EPROTO;
}

/* Op-specific lengths are as binding as the generic header. */
static int xlcan_reply_format_error(struct xlcan_priv *priv, u16 op, int len)
{
	dev_err_ratelimited(&priv->usb->intf->dev,
		"Ungueltiges 0x%04X-Antwortlayout (%d B), Resync\n", op, len);
	priv->usb->need_drain = true;
	return -EPROTO;
}

/* Read reply. IMPORTANT (fix v0.1l, proven 2026-12-22): the read
 * ALWAYS requests the full remaining buffer capacity, NOT just 64 B. Reason: the
 * FW sends the reply in <= 64 B packets; a reply with >= 10
 * records (217 B) has an EXACTLY 64 B packet as its first chunk.
 * With a read limited to 64 B, the packet fills the buffer exactly
 * WITHOUT a short-packet end -> USB stack reports -EOVERFLOW (-75) and
 * the complete drain fails (D5: delivered=0 @200 fps; with <= 57 B
 * replies it worked moderately). Bulk IN with a large buffer delivers
 * multiple packets at once and terminates cleanly on the short packet
 * at the end of the reply. Return: total length or -errno. */
static int xlcan_reply_recv(struct xlcan_priv *priv, u16 op,
			    u8 *buf, int cap, int tmo_ms)
{
	int got = 0, ret;
	unsigned long deadline =
		jiffies + msecs_to_jiffies(XLCAN_REPLY_BUDGET_MS);

	while (time_before(jiffies, deadline)) {
		int actual = 0;

		ret = usb_bulk_msg(priv->usb->udev,
				   usb_rcvbulkpipe(priv->usb->udev, XLCAN_EP_IN),
				   buf + got,
				   cap - got,
				   &actual, tmo_ms);
		if (ret == -ETIMEDOUT) {
			/* Count bytes already delivered even on timeout. */
			got += actual;
			ret = xlcan_reply_check(priv, op, buf, got, cap);
			if (ret < 0)
				return ret;
			if (ret > 0)
				return got;
			break;
		}
		if (ret == -EPIPE) {
			ret = usb_clear_halt(priv->usb->udev,
					     usb_rcvbulkpipe(priv->usb->udev,
							     XLCAN_EP_IN));
			if (ret) {
				priv->usb->need_drain = true;
				return ret;
			}
			continue;
		}
		if (ret < 0) {
			priv->usb->need_drain = true;
			return ret;
		}
		got += actual;
		ret = xlcan_reply_check(priv, op, buf, got, cap);
		if (ret < 0)
			return ret;
		if (ret > 0)
			return got;
	}
	if (got > 0) {
		/* An incoming header without complete payload is also
 * a desync. The shared buffer must not appear to be a complete reply
 * using old bytes from an earlier op. */
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Unvollstaendige Antwort auf 0x%04X (%d B), Resync\n",
			op, got);
		priv->usb->need_drain = true;
		return -EPROTO;
	}
	return -ETIMEDOUT;
}

/* Drain phase after desync: read until the stream has been idle 2x
 * (proven practice: empty the EP before new commands are sent). Only an
 * actually cleanly completed drain clears need_drain. */
static int xlcan_drain(struct xlcan_priv *priv)
{
	int ret, idle = 0;

	while (idle < 2) {
		int actual = 0;

		ret = usb_bulk_msg(priv->usb->udev,
				   usb_rcvbulkpipe(priv->usb->udev, XLCAN_EP_IN),
				   priv->usb->drain_buf,
				   sizeof(priv->usb->drain_buf), &actual,
				   XLCAN_RESYNC_IDLE_MS);
		if (ret == -EPIPE) {
			ret = usb_clear_halt(priv->usb->udev,
					     usb_rcvbulkpipe(priv->usb->udev,
							     XLCAN_EP_IN));
			if (ret)
				return ret;
			/* EPIPE is not an idle read; after clear_halt and any
 * data, two real idle reads are required again. */
			idle = 0;
		} else if (ret < 0 && ret != -ETIMEDOUT) {
			/* need_drain remains set: do not write a command to an
 * endpoint proven to be still unclean. */
			return ret;
		} else if (actual > 0) {
			/* Data shortly before a timeout is not idle either. */
			idle = 0;
		} else {
			idle++;
		}
	}
	priv->usb->need_drain = false;
	return 0;
}

/* A complete transfer: send command, read reply.
 * Caller holds cmd_lock. Return: reply length (>= 16) or -errno. */
static int xlcan_xfer_tmo(struct xlcan_priv *priv, u16 op,
			  const void *payload, int plen,
			  u8 *reply, int cap, int tmo_ms)
{
	int ret;

	if (priv->usb->need_drain) {
		ret = xlcan_drain(priv);
		if (ret)
			return ret;
	}
	ret = xlcan_cmd_send(priv, op, payload, plen);
	if (ret) {
		/* An OUT error can also leave an IN reply behind after a
 * partially sent command. */
		priv->usb->need_drain = true;
		return ret;
	}
	return xlcan_reply_recv(priv, op, reply, cap, tmo_ms);
}

static int xlcan_xfer(struct xlcan_priv *priv, u16 op,
		      const void *payload, int plen,
		      u8 *reply, int cap)
{
	return xlcan_xfer_tmo(priv, op, payload, plen, reply, cap,
			      XLCAN_IO_TIMEOUT_MS);
}

/* ---- Asynchronous 0x21 round trip ---------------------------------------
 * The FW has no push endpoint: OUT and IN remain a cmd->reply pair.
 * Only waiting is replaced by preallocated URBs. The caller
 * holds cmd_lock; thus no synchronous op can use the same buffer
 * during an active RX URB. */
static void xlcan_rx_urb_complete(struct urb *urb)
{
	struct xlcan_priv *priv = urb->context;

	/* Atomic context: intentionally only an error marker and completion. */
	priv->usb->rx_urb_error = urb->status;
	complete(&priv->usb->rx_done);
}

static int xlcan_rx_urb_wait(struct xlcan_priv *priv, struct urb *urb,
			     int *actual, int timeout_ms, bool count_timeout)
{
	unsigned long remaining;
	int ret;

	*actual = 0;
	reinit_completion(&priv->usb->rx_done);
	priv->usb->rx_urb_error = 0;
	ret = usb_submit_urb(urb, GFP_KERNEL);
	if (ret) {
		usb_kill_urb(urb);
		return ret;
	}
	priv->usb->rx_urb_submitted++;
	remaining = wait_for_completion_timeout(&priv->usb->rx_done,
			msecs_to_jiffies(timeout_ms));
	if (!remaining) {
		/* Save status BEFORE the kill. usb_kill_urb() typically produces
 * -ENOENT on self-unlink; that is not a
 * device error here. Other errors reported before/after the kill
 * still apply. */
		ret = READ_ONCE(priv->usb->rx_urb_error);
		usb_kill_urb(urb);
		*actual = urb->actual_length;
		if (ret == 0) {
			ret = READ_ONCE(priv->usb->rx_urb_error);
			if (ret == -ENOENT)
				ret = 0;
		}
		if (ret)
			return ret == -ETIMEDOUT ? -EIO : ret;
		if (count_timeout)
			priv->usb->rx_urb_timeouts++;
		return -ETIMEDOUT;
	}
	ret = priv->usb->rx_urb_error;
	if (ret) {
		usb_kill_urb(urb);
		*actual = urb->actual_length;
		/* Only wait_for_completion_timeout() may count as a retryable
 * empty timeout, never an URB timeout status of its own. */
		return ret == -ETIMEDOUT ? -EIO : ret;
	}
	*actual = urb->actual_length;
	return 0;
}

static u32 xlcan_rx_alloc_request_id(struct xlcan_usb *usb)
{
	u32 id = usb->rx_next_request_id + 1;

	/* request_id=0 is reserved/invalid for the host; on wrap
 * it is skipped. ack_request_id=0 still means
 * explicitly "no ACK". */
	if (id == 0)
		id = 1;
	usb->rx_next_request_id = id;
	usb->rx_outstanding_id = id;
	usb->rx_outstanding = true;
	return id;
}

static int xlcan_rx_cmd_submit(struct xlcan_priv *priv)
{
	struct xlcan_usb *usb = priv->usb;
	u32 request_id = xlcan_rx_alloc_request_id(usb);
	u32 ack_id = usb->rx_last_complete_valid ?
		     usb->rx_last_complete_id : 0;
	int actual = 0;
	int ret;

	put_unaligned_le16(XLCAN_OP_RX_POLL, &usb->cmd_buf[0]);
	put_unaligned_le16(0, &usb->cmd_buf[2]);
	put_unaligned_le32(XLCAN_OP21_CMD_PAYLOAD_LEN, &usb->cmd_buf[4]);
	put_unaligned_le32(request_id, &usb->cmd_buf[8]);
	put_unaligned_le32(ack_id, &usb->cmd_buf[12]);
	usb->cmd_buf[16] = XLCAN_RXQ_SLOTS;
	usb_fill_bulk_urb(usb->rx_cmd_urb, usb->udev,
			  usb_sndbulkpipe(usb->udev, XLCAN_EP_OUT),
			  usb->cmd_buf, XLCAN_CMD_HDR + XLCAN_OP21_CMD_PAYLOAD_LEN,
			  xlcan_rx_urb_complete, priv);
	ret = xlcan_rx_urb_wait(priv, usb->rx_cmd_urb, &actual,
				XLCAN_RX_POLL_TMO_MS, true);
	if (ret || actual != XLCAN_CMD_HDR + XLCAN_OP21_CMD_PAYLOAD_LEN) {
		usb->rx_outstanding = false;
		return ret ? ret : -EIO;
	}
	return 0;
}

/* OP21-specific parser: 9 B header, request ID, and exact record length.
 * 1 = complete, 0 = more bytes needed, -EPROTO = desync.
 * A foreign/late request ID is never accepted as our own reply
 * and triggers neither delivery nor an ACK update. */
static int xlcan_rx_reply_check(struct xlcan_priv *priv, u32 request_id,
				const u8 *buf, int got, int cap)
{
	struct xlcan_usb *usb = priv->usb;
	u16 errcode;
	u8 n;
	int expected;

	if (got < XLCAN_OP21_REPLY_HDR)
		return 0;
	if (get_unaligned_le16(&buf[0]) != XLCAN_OP21_REPLY_MAGIC) {
		dev_err_ratelimited(&usb->intf->dev,
			"0x21-Desync (Op %04X statt 00A1), Resync\n",
			get_unaligned_le16(&buf[0]));
		goto desync;
	}
	errcode = get_unaligned_le16(&buf[2]);
	if (errcode != 0) {
		dev_err_ratelimited(&usb->intf->dev,
			"0x21-FW-Fehler errcode=%u, Resync\n", errcode);
		goto desync;
	}
	if (get_unaligned_le32(&buf[4]) != request_id) {
		dev_err_ratelimited(&usb->intf->dev,
			"0x21-Request-ID-Mismatch (%u statt %u), Resync\n",
			get_unaligned_le32(&buf[4]), request_id);
		goto desync;
	}
	n = buf[8];
	if (n > XLCAN_RXQ_SLOTS) {
		dev_err_ratelimited(&usb->intf->dev,
			"0x21 ungueltige Record-Zahl %u, Resync\n", n);
		goto desync;
	}
	expected = XLCAN_OP21_REPLY_HDR + n * XLCAN_REC_LEN;
	if (expected > cap)
		goto desync;
	if (got > expected) {
		dev_err_ratelimited(&usb->intf->dev,
			"0x21 trailing/coalesced Bytes (%d statt %d), Resync\n",
			got, expected);
		goto desync;
	}
	return got == expected ? 1 : 0;

desync:
	usb->need_drain = true;
	return -EPROTO;
}

/* An exactly matching short read can already appear valid even though
 * trailing bytes are only in the next URB. Before delivery/ACK, make exactly
 * one short read attempt: timeout without bytes = clean, any other byte count/error
 * = fail-closed. */
static int xlcan_rx_trailing_check(struct xlcan_priv *priv, u32 request_id,
				   u8 *buf, int got)
{
	struct xlcan_usb *usb = priv->usb;
	int complete = got;
	int actual = 0;
	int ret;

	usb_fill_bulk_urb(usb->rx_reply_urb, usb->udev,
			  usb_rcvbulkpipe(usb->udev, XLCAN_EP_IN),
			  buf + got, XLCAN_REPLY_CAP - got,
			  xlcan_rx_urb_complete, priv);
	ret = xlcan_rx_urb_wait(priv, usb->rx_reply_urb, &actual,
				XLCAN_RX_TRAILING_TMO_MS, false);
	got += actual;
	if (ret == -ETIMEDOUT && actual == 0)
		return complete;
	if (ret < 0 && ret != -ETIMEDOUT) {
		usb->need_drain = true;
		return ret;
	}
	if (got == complete)
		return complete; /* zero-length URB, no trailing bytes */
	ret = xlcan_rx_reply_check(priv, request_id, buf, got,
				   XLCAN_REPLY_CAP);
	if (ret >= 0) {
		usb->need_drain = true;
		return -EPROTO;
	}
	return ret;
}

/* Like xlcan_reply_recv(), but with the one preallocated IN URB and the
 * OP21 parser. The 500 ms total budget and 20 ms individual timeout remain
 * for one attempt; retries are bounded by xlcan_rx_xfer(). */
static int xlcan_rx_reply_recv(struct xlcan_priv *priv, u32 request_id)
{
	u8 *buf = priv->usb->reply_buf;
	unsigned long deadline =
		jiffies + msecs_to_jiffies(XLCAN_REPLY_BUDGET_MS);
	int got = 0;

	while (time_before(jiffies, deadline)) {
		int actual = 0;
		int ret;

		usb_fill_bulk_urb(priv->usb->rx_reply_urb, priv->usb->udev,
				  usb_rcvbulkpipe(priv->usb->udev, XLCAN_EP_IN),
				  buf + got, XLCAN_REPLY_CAP - got,
				  xlcan_rx_urb_complete, priv);
		ret = xlcan_rx_urb_wait(priv, priv->usb->rx_reply_urb, &actual,
					XLCAN_RX_POLL_TMO_MS, true);
		/* Error/timeout URBs can also already have delivered bytes.
 * Never turn that into a clean got=0 retry. */
		got += actual;
		if (ret == -ETIMEDOUT) {
			ret = xlcan_rx_reply_check(priv, request_id, buf, got,
						   XLCAN_REPLY_CAP);
			if (ret < 0)
				return ret;
			if (ret > 0)
				return xlcan_rx_trailing_check(priv, request_id,
							       buf, got);
			break;
		}
		if (ret == -EPIPE) {
			ret = usb_clear_halt(priv->usb->udev,
					     usb_rcvbulkpipe(priv->usb->udev,
							     XLCAN_EP_IN));
			if (ret) {
				priv->usb->need_drain = true;
				return ret;
			}
			continue;
		}
		if (ret < 0) {
			priv->usb->need_drain = true;
			return ret;
		}
		ret = xlcan_rx_reply_check(priv, request_id, buf, got,
					   XLCAN_REPLY_CAP);
		if (ret < 0)
			return ret;
		if (ret > 0)
			return xlcan_rx_trailing_check(priv, request_id, buf, got);
	}

	/* No bytes = normal timeout. Any started but not
 * completely received reply is a desync instead. */
	if (got > 0) {
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Unvollstaendige 0x21-Antwort (%d B), Resync\n", got);
		priv->usb->need_drain = true;
		return -EPROTO;
	}
	return -ETIMEDOUT;
}

static int xlcan_rx_xfer(struct xlcan_priv *priv)
{
	struct xlcan_usb *usb = priv->usb;
	int ret = 0;

	if (usb->need_drain) {
		ret = xlcan_drain(priv);
		if (ret)
			return ret;
	}

	/* Exactly one outstanding OP21. On got=0, retry after a short pause with
 * a fresh request_id; ack_request_id remains the last fully received+processed
 * reply. Peek makes the retry idempotent. The parser treats late/foreign
 * IDs as desync. */
	for (int attempt = 0; attempt < XLCAN_RX_RETRY_MAX; attempt++) {
		ret = xlcan_rx_cmd_submit(priv);
		if (ret) {
			usb->need_drain = true;
			return ret;
		}
		ret = xlcan_rx_reply_recv(priv, usb->rx_outstanding_id);
		if (ret >= 0)
			return ret;
		if (ret != -ETIMEDOUT) {
			usb->rx_outstanding = false;
			return ret;
		}

		usb->rx_retry_count++;
		if (attempt + 1 < XLCAN_RX_RETRY_MAX) {
			msleep(XLCAN_RX_RETRY_BACKOFF_MS);
			continue;
		}

		/* No reply after the bounded retry: the stage remains
 * unACKed and therefore safe. Before any other op or
 * next poll, quarantine/drain so that a late reply is never
 * blindly assigned. */
		usb->rx_outstanding = false;
		usb->need_drain = true;
		return -ETIMEDOUT;
	}
	return -ETIMEDOUT;
}

static void xlcan_rx_urb_kill(struct xlcan_usb *usb)
{
	if (usb->rx_cmd_urb)
		usb_kill_urb(usb->rx_cmd_urb);
	if (usb->rx_reply_urb)
		usb_kill_urb(usb->rx_reply_urb);
}

static void xlcan_rx_urb_free(struct xlcan_usb *usb)
{
	/* First synchronously kill both URBs, only then free the URB objects
 * and finally the USB structure (completion UAF protection). */
	xlcan_rx_urb_kill(usb);
	if (usb->rx_cmd_urb) {
		usb_free_urb(usb->rx_cmd_urb);
		usb->rx_cmd_urb = NULL;
	}
	if (usb->rx_reply_urb) {
		usb_free_urb(usb->rx_reply_urb);
		usb->rx_reply_urb = NULL;
	}
}

/* v0.1q: async config change from within probe requires a forward declaration
 * of usb_driver (definition below). */
static struct usb_driver xlcan_usb_driver;

/* Classify who is responding on the interface: 1 = boot code
 * ("bootcode:" from reply[4], reply starts {0xB3,0x00} = op|0x80),
 * 0 = runtime FW (0x90 header), <0 = no reply/error.
 * Raw query like fwloader: 4 B {0x33,0,0,0}. */
static int xlcan_boot_xfer(struct usb_device *udev,
			   const void *cmd, int cmdlen,
			   u8 *reply, int expect_ms, int expect_len,
			   struct device *logdev, u8 op);

static int xlcan_boot_mode(struct usb_interface *intf)
{
	struct usb_device *udev = interface_to_usbdev(intf);
	u8 *cmd, *rep;
	int len, ret;

	cmd = kmalloc(4, GFP_KERNEL);
	rep = kmalloc(2 * XLCAN_REPLY_CAP, GFP_KERNEL);
	if (!cmd || !rep) {
		kfree(cmd);
		kfree(rep);
		return -ENOMEM;
	}
	memset(cmd, 0, 4);
	cmd[0] = 0x33;
	len = xlcan_boot_xfer(udev, cmd, 4, rep, 1500, 13, &intf->dev, 0x33);
	if (len < 13) {
		ret = len < 0 ? len : -EIO;
		goto out;
	}
	if (rep[0] == 0x90) {
		ret = 0;
		goto out;
	}
	if (rep[0] == 0xB3 && memcmp(&rep[4], "bootcode:", 9) == 0) {
		ret = 1;
		goto out;
	}
	ret = 0;
out:
	kfree(cmd);
	kfree(rep);
	return ret;
}

/* ---- Boot code FW loader (Config 1) -------------------------------------- *
 *
 * If the boot code is running (Config 1), the driver loads our openfw itself
 * via request_firmware() into SRAM and starts it - as cancasexl-linux
 * does for the OEM FW, only with our license-free image.
 * Proven boot code facts (fwloader.py 2026-12-22, pcap analysis):
 *  - Boot code: Config 1, bulk EP 0x01 OUT / 0x81 IN (like the FW).
 *  - op 0x33 (u16 op, u16 0): boot code replies with a string containing
 *    "bootcode:" from reply offset 4 (natural boot gate).
 *  - op 0x41: 60 B null payload, 60 B reply (handshake).
 *  - op 0x40: {u16 0x40, u16 final, u16 0, u32 ram_addr, u32 len,
 *    data..., 0x00}. len must ALWAYS be padded to the full 1265 B (the
 *    boot code knows no smaller 0x40 commands; padding lands in free
 *    RAM behind the image). Non-final: 6 B ACK {0xC0,0x00, 0,0, ...}.
 *    FINAL: NO ACK - the boot code starts the image immediately, the USB
 *    side is handed over (reply loss = success!).
 *  - ONE packet per direction can be lost from a reply on a toggle parity mismatch:
 *    simply resend the command (the boot code writes the same data to
 *    the same address = idempotent), drain first.
 *  - The password/flash chain (0x15/0x11/0x12/0x13) is NOT used:
 *    RAM path 0x40 is password-free and has zero flash risk.
 * After starting, the device re-enumerates as Config 2; we do NOT bind the
 * Config 1 interface and are probed again on the new device.
 */
#define XLCAN_FW_FILE		"cancase-openfw.bin"
#define XLCAN_BOOT_RAM_BASE	0x15000
#define XLCAN_BOOT_CHUNK	1265
#define XLCAN_BOOT_HDR		14	/* 2+2+2+4+4, then data		*/
#define XLCAN_BOOT_TMO_MS	2000	/* per individual read/write	*/
#define XLCAN_BOOT_RETRIES	4	/* toggle-drop resend		*/
/* Boot code SRAM window: [0x15000, 0x40000) */
#define XLCAN_BOOT_MAX_SIZE	(0x40000 - XLCAN_BOOT_RAM_BASE)

static bool fw_load = true;
module_param(fw_load, bool, 0644);
MODULE_PARM_DESC(fw_load, "Bootcode-Modus (Config 1): openfw automatisch laden (0 = aus)");
MODULE_FIRMWARE(XLCAN_FW_FILE);

static void xlcan_boot_drain(struct usb_device *udev, u8 *buf)
{
	int actual;

	for (;;) {
		if (usb_bulk_msg(udev, usb_rcvbulkpipe(udev, XLCAN_EP_IN),
				 buf, XLCAN_REPLY_CAP, &actual, 100))
			break;
		if (actual == 0)
			break;
	}
}

/* A boot code command expecting a reply. Reply loss (toggle
 * drop) => drain and resend the command (proven idempotent). */
static int xlcan_boot_xfer(struct usb_device *udev,
			   const void *cmd, int cmdlen,
			   u8 *reply, int expect_ms, int expect_len,
			   struct device *logdev, u8 op)
{
	int ret, actual, got, err = -ETIMEDOUT;

	for (int tries = 0; tries < XLCAN_BOOT_RETRIES; tries++) {
		ret = usb_bulk_msg(udev, usb_sndbulkpipe(udev, XLCAN_EP_OUT),
				   (void *)cmd, cmdlen, &actual,
				   XLCAN_BOOT_TMO_MS);
		if (ret) {
			err = ret;
			dev_err_ratelimited(logdev,
				"Boot op 0x%02x: Schreibfehler %d (Versuch %d)\n",
				op, ret, tries + 1);
			continue;
		}
		got = 0;
		for (int rd = 0; rd < 4 && got < expect_len; rd++) {
			ret = usb_bulk_msg(udev,
					   usb_rcvbulkpipe(udev, XLCAN_EP_IN),
					   reply + got, XLCAN_REPLY_CAP - got,
					   &actual, expect_ms);
			if (ret) {
				err = ret;
				break;
			}
			got += actual;
		}
		if (got >= expect_len)
			return got;
		dev_err_ratelimited(logdev,
			"Boot op 0x%02x: Reply unvollstaendig (%d/%d B, err %d, Versuch %d)\n",
			op, got, expect_len, err, tries + 1);
		xlcan_boot_drain(udev, reply + XLCAN_REPLY_CAP);
	}
	return err;
}

/* Verify boot code mode (op 0x33, "bootcode:" from offset 4).
 * IMPORTANT (v0.1o): command buffer is in the HEAP (cmd), NEVER on the
 * stack - usb_bulk_msg with a stack buffer is proven broken (Kernel
 * 7.0: "transfer buffer is on stack" WARN + -EAGAIN/-11, first seen at
 * 155 s; WARN_ONCE hides later occurrences). */
static int xlcan_boot_check(struct usb_device *udev, u8 *cmd, u8 *rep,
			    struct device *logdev)
{
	int len;

	memset(cmd, 0, 4);
	cmd[0] = 0x33;
	len = xlcan_boot_xfer(udev, cmd, 4, rep, 1500, 13, logdev, 0x33);

	if (len < 13)
		return len < 0 ? len : -EIO;
	if (memcmp(&rep[4], "bootcode:", 9) != 0)
		return -ENOENT;	/* not the boot code			*/
	return 0;
}

/* Complete RAM download + start. Return 0 = image started. */
static int xlcan_boot_load(struct usb_interface *intf)
{
	struct usb_device *udev = interface_to_usbdev(intf);
	const struct firmware *fw;
	u8 *cmd, *rep;
	size_t off, last;
	int ret, len;

	ret = request_firmware(&fw, XLCAN_FW_FILE, &intf->dev);
	if (ret) {
		dev_err(&intf->dev,
			"Firmware %s nicht gefunden (%d): nach /lib/firmware/ legen oder fw_load=0 - kein Bind\n",
			XLCAN_FW_FILE, ret);
		return ret;
	}
	if (fw->size == 0 || fw->size > XLCAN_BOOT_MAX_SIZE) {
		dev_err(&intf->dev, "Firmware %s: unpassende Groesse %zu\n",
			XLCAN_FW_FILE, fw->size);
		release_firmware(fw);
		return -EINVAL;
	}

	/* DMA-safe buffers (NO stack buffers, Kernel 7.0 rule) */
	cmd = kmalloc(XLCAN_BOOT_HDR + XLCAN_BOOT_CHUNK + 1, GFP_KERNEL);
	rep = kmalloc(2 * XLCAN_REPLY_CAP, GFP_KERNEL);
	if (!cmd || !rep) {
		kfree(cmd);
		kfree(rep);
		release_firmware(fw);
		return -ENOMEM;
	}

	xlcan_boot_drain(udev, rep);
	ret = xlcan_boot_check(udev, cmd, rep, &intf->dev);
	if (ret) {
		if (ret == -ENOENT)
			dev_info(&intf->dev,
				 "Config 1, aber kein Bootcode-Ident - kein FW-Load\n");
		goto out;
	}
	/* Remove 0x33 reply remnants (if longer than one packet),
 * then op 0x41 handshake (60 B null payload, 60 B reply).
 * Command is in the HEAP buffer cmd (v0.1o, stack rule). */
	xlcan_boot_drain(udev, rep);
	memset(cmd, 0, 60);
	cmd[0] = 0x41;
	len = xlcan_boot_xfer(udev, cmd, 60, rep,
			     XLCAN_BOOT_TMO_MS, 60, &intf->dev, 0x41);
	if (len < 60) {
		dev_err(&intf->dev,
			"Bootcode 0x41 Handshake fehlgeschlagen: %d (rep %*ph)\n",
			len, len > 0 ? min(len, 16) : 0, rep);
		ret = len < 0 ? len : -EIO;
		goto out;
	}

	last = fw->size % XLCAN_BOOT_CHUNK;
	if (last == 0)
		last = XLCAN_BOOT_CHUNK;
	for (off = 0; off < fw->size; off += XLCAN_BOOT_CHUNK) {
		bool final = (off + XLCAN_BOOT_CHUNK >= fw->size);
		size_t dlen = final ? last : XLCAN_BOOT_CHUNK;

		put_unaligned_le16(0x40, &cmd[0]);
		put_unaligned_le16(final ? 1 : 0, &cmd[2]);
		put_unaligned_le16(0, &cmd[4]);
		put_unaligned_le32(XLCAN_BOOT_RAM_BASE + off, &cmd[6]);
		put_unaligned_le32(XLCAN_BOOT_CHUNK, &cmd[10]);
		memcpy(&cmd[XLCAN_BOOT_HDR], fw->data + off, dlen);
		/* pad to full chunk length (proven boot code rule) */
		memset(&cmd[XLCAN_BOOT_HDR + dlen], 0,
		       XLCAN_BOOT_CHUNK - dlen);
		cmd[XLCAN_BOOT_HDR + XLCAN_BOOT_CHUNK] = 0x00;

		if (final) {
			/* FINAL SEMANTICS (fwloader proof 2026-12-13 +
 * replug test v0.1o 2026-12-22): the boot code
 * starts the image EITHER itself on the final
 * chunk (no ACK, USB is handed over) OR it
 * ACKs and expects the vendor start command
 * (ctrl: bmRequestType 0x40, bRequest 1,
 * wValue 1) - fwloader ALWAYS sends it; after
 * auto-start it harmlessly disappears into the void.
 * v0.1n/o left the ACK unhandled and never sent
 * the start command => the device remained in
 * boot code (no re-enumeration, proven). */
			int actual, wret, rret, ractual = 0;
			bool acked = false;

			/* A write error is a real error (reply
 * loss instead = success); only the ACK
 * may be missing. */
			wret = usb_bulk_msg(udev,
					    usb_sndbulkpipe(udev, XLCAN_EP_OUT),
					    cmd,
					    XLCAN_BOOT_HDR + XLCAN_BOOT_CHUNK + 1,
					    &actual, XLCAN_BOOT_TMO_MS);
			if (wret) {
				dev_err(&intf->dev,
					"Final-Chunk-Schreibfehler: %d\n", wret);
				ret = wret;
				goto out;
			}
			/* ACK attempt (500 ms, like fwloader): ACK
 * {0xC0,0x00,0,0} = boot code did NOT
 * start itself. */
			rret = usb_bulk_msg(udev,
					   usb_rcvbulkpipe(udev, XLCAN_EP_IN),
					   rep, XLCAN_REPLY_CAP, &ractual,
					   500);
			if (rret == 0 && ractual >= 6 &&
			    rep[0] == 0xC0 && rep[1] == 0x00 &&
			    rep[2] == 0x00 && rep[3] == 0x00)
				acked = true;
			dev_info(&intf->dev,
				 "Final-Chunk: %s - sende Start-Kommando\n",
				 acked ? "ACK (kein Auto-Start des Bootcodes)"
				       : "kein ACK (Auto-Start angenommen)");
			/* ALWAYS send the vendor start command
 * (fwloader semantics); an error after auto-
 * start (USB gone) is normal and harmless. */
			rret = usb_control_msg(udev,
					usb_sndctrlpipe(udev, 0),
					1, 0x40, 1, 0, NULL, 0,
					XLCAN_BOOT_TMO_MS);
			if (rret < 0)
				dev_info(&intf->dev,
					 "Start-Kommando: %d (negativ ist nach Auto-Start normal)\n",
					 rret);
			break;
		}
		/* Non-final: 6 B ACK {0xC0,0x00, errcode 0} */
		len = xlcan_boot_xfer(udev, cmd,
				      XLCAN_BOOT_HDR + XLCAN_BOOT_CHUNK + 1,
				      rep, XLCAN_BOOT_TMO_MS, 6,
				      &intf->dev, 0x40);
		if (len < 6 || rep[0] != 0xC0 || rep[1] != 0x00 ||
		    rep[2] != 0x00 || rep[3] != 0x00) {
			dev_err(&intf->dev,
				"Download verweigert bei RAM+0x%zx (len=%d rep %*ph)\n",
				off, len, (len > 0 ? min(len, 6) : 0), rep);
			ret = -EIO;
			goto out;
		}
	}

	dev_info(&intf->dev,
		 "openfw (%zu B) nach RAM geladen und gestartet - Ident-Bind folgt\n",
		 fw->size);
	ret = 0;
out:
	kfree(cmd);
	kfree(rep);
	release_firmware(fw);
	return ret;
}

/* ---- Firmware operations ------------------------------------------------------ */

static int xlcan_fw_ident(struct xlcan_priv *priv, char *str, int cap)
{
	u8 *reply = priv->usb->reply_buf;
	u32 payload_len;
	int len, n;

	len = xlcan_xfer(priv, XLCAN_OP_IDENT, NULL, 0, reply, XLCAN_REPLY_CAP);
	if (len < 0)
		return len;
	if (len < XLCAN_REPLY_HDR || reply[2] != 0)
		return -EIO;
	payload_len = get_unaligned_le32(&reply[12]);
	/* Fail-closed: only a fully received, non-empty identification
 * that exactly fits the receive and destination buffers. */
	if (payload_len == 0 || payload_len >= (u32)cap ||
	    payload_len != (u32)(len - XLCAN_REPLY_HDR))
		return xlcan_reply_format_error(priv, XLCAN_OP_IDENT, len);
	n = (int)payload_len;
	memcpy(str, &reply[XLCAN_REPLY_HDR], n);
	str[n] = '\0';
	return 0;
}

/* Complete version token after the already checked prefix:
 * " v<digits>.<digits>" and optionally exactly "-selftest". Prevents
 * sscanf from accepting signs, whitespace, or appended garbage. */
static bool xlcan_fw_version_token_valid(const char *ident)
{
	const char *p = ident + XLCAN_IDENT_PREFIX_LEN;

	if (p[0] != ' ' || p[1] != 'v')
		return false;
	p += 2;
	if (*p < '0' || *p > '9')
		return false;
	while (*p >= '0' && *p <= '9')
		p++;
	if (*p != '.')
		return false;
	p++;
	if (*p < '0' || *p > '9')
		return false;
	while (*p >= '0' && *p <= '9')
		p++;
	return *p == '\0' || strcmp(p, "-selftest") == 0;
}

static int xlcan_validate_ctrlmode(struct xlcan_priv *priv, u32 bitrate)
{
	if ((priv->can.ctrlmode & CAN_CTRLMODE_3_SAMPLES) &&
	    bitrate > 500000)
		return -EOPNOTSUPP;
	return 0;
}

/* op 0x25: bitrate + listen-only + bus-off policy + ctrlmode + channel.
 * FW >= 0.14: always 9 B; the ninth payload byte (cmd[16]) is priv->ch.
 * Flags: bit 0 = listen-only, bit 1 = 0 (NOTIFY), bit 2 = loopback,
 * bit 3 = triple sampling. Re-init affects only priv->ch. */
static int xlcan_fw_config(struct xlcan_priv *priv, u32 bitrate)
{
	u8 payload[9] = { 0 };
	u8 *reply = priv->usb->reply_buf;
	u32 flags = (priv->can.ctrlmode & CAN_CTRLMODE_LISTENONLY) ? 1u : 0u;
	/* Bit 1 remains NOTIFY = 0, for both channels. */
	int len, ret;

	ret = xlcan_validate_ctrlmode(priv, bitrate);
	if (ret)
		return ret;
	if (priv->can.ctrlmode & CAN_CTRLMODE_LOOPBACK)
		flags |= 4u;
	if (priv->can.ctrlmode & CAN_CTRLMODE_3_SAMPLES)
		flags |= 8u;
	put_unaligned_le32(bitrate, &payload[0]);
	put_unaligned_le32(flags, &payload[4]);
	payload[8] = priv->ch;
	/* The 0x25 reply arrives only after can_init_channel (teardown busy wait
 * 50 ms + sja_full_init + engine dances ~60 ms). The 50 ms budget
 * is guaranteed to produce -110; the delayed reply then collides
 * with the 0x21 poll (op mismatch 0x25 instead of 0x21) -> desync cascade.
 * Proven in the acceptance run 2026-12-26. Only this op gets 500 ms;
 * 0x21/0x23/0x46 retain their previous timeouts. */
	len = xlcan_xfer_tmo(priv, XLCAN_OP_CONFIG, payload, 9,
			     reply, XLCAN_REPLY_CAP,
			     XLCAN_CONFIG_REPLY_TMO_MS);
	if (len < 0)
		return len;
	if (len != XLCAN_REPLY_HDR + 1 ||
	    get_unaligned_le32(&reply[12]) != 1)
		return xlcan_reply_format_error(priv, XLCAN_OP_CONFIG, len);
	/* Check header status (0x03 = reject) and init result in the payload
 * byte (op_dispatch.c op 0x25: r[16] = init rc,
 * 0 = ok, 1 = can_init_channel failed). */
	if (reply[2] != 0)
		return -EIO;
	if (reply[XLCAN_REPLY_HDR] != 0)
		return -EIO;
	/* The first TX after every successful 0x25 configuration may
 * run immediately; the pacing gate starts only after this TX. */
	priv->next_tx = 0;
	return 0;
}

static int xlcan_fw_tx(struct xlcan_priv *priv, const struct can_frame *cf)
{
	u8 bin[XLCAN_TX_BIN_LEN];
	u8 *reply = priv->usb->reply_buf;
	canid_t id;
	int ret, len;

	/* Pure CAN ID without EFF/RTR flags; the flags are in separate
 * bytes. data is always buffered with CAN_MAX_DLEN; dlc limits
 * the valid bytes in the FW. FW >= 0.8 knows only this TX path. */
	id = cf->can_id & (cf->can_id & CAN_EFF_FLAG ?
			  CAN_EFF_MASK : CAN_SFF_MASK);
	memset(bin, 0, sizeof(bin));
	bin[0] = (cf->can_id & CAN_EFF_FLAG) ? 1u : 0u;
	bin[1] = (cf->can_id & CAN_RTR_FLAG) ? 1u : 0u;
	bin[2] = cf->can_dlc;
	bin[3] = priv->ch;
	put_unaligned_le32(id, &bin[4]);
	memcpy(&bin[8], cf->data, CAN_MAX_DLEN);

	len = xlcan_xfer(priv, XLCAN_OP_TX_BIN, bin, XLCAN_TX_BIN_LEN,
			 reply, XLCAN_REPLY_CAP);
	if (len < 0)
		return len;
	if (len != XLCAN_REPLY_HDR + 1 ||
	    get_unaligned_le32(&reply[12]) != 1)
		return xlcan_reply_format_error(priv, XLCAN_OP_TX_BIN, len);
	/* Evaluate header status before the payload: an error reply must
 * never count as a parse-OK submission. Any FW echo arrives
 * via the normal FW RX path; kernel local loopback is
 * independent of it. */
	if (reply[2] != 0)
		return -EIO;
	/* FW status is in the PAYLOAD (reply[16], op_dispatch.c op 0x23):
 * 0 = parsed (CAN sending occurs AFTER the reply, deferred; result
 * only in 0x46 last_tx_rc), 2 = reject. */
	ret = reply[XLCAN_REPLY_HDR];
	if (ret == 0)
		return 0;
	if (ret == 2)
		return -EPROTO;
	return -EIO;
}

/* ltick is a modulo-2^32 counter at about 1330 Hz. host_now is sampled
 * once per 0x21 reply in CLOCK_REALTIME. The correlation assumes that
 * records and reply are only about one poll interval apart;
 * re-anchoring on each reply limits drift to exactly that interval.
 * Signed differences preserve burst order and the u32 wrap (provided
 * the distance stays below half the counter range). */
static ktime_t xc_ltick_to_ktime(struct xlcan_usb *usb, u32 ltick,
				 ktime_t host_now)
{
	s32 delta;

	/* Before the first reference, only the host arrival time is reliable. */
	if (!usb->ltick_valid)
		return host_now;
	delta = (s32)(ltick - usb->ltick_ref);
	return ktime_add_ns(usb->t_ref_ns,
			    (s64)delta * (s64)usb->tick_ns_est);
}

/* Exactly one call per non-empty reply. The rate is estimated only
 * from two reply anchors more than 100 ms apart. A burst with
 * identical host_now can therefore neither drive the rate toward 0
 * nor make it spike. The clamp and the 1/8 EMA additionally smooth
 * outliers. */
static void xc_ltick_resync(struct xlcan_usb *usb, u32 ltick,
			    ktime_t host_now)
{
	if (usb->ltick_valid) {
		s64 elapsed_ns = ktime_to_ns(ktime_sub(host_now,
						       usb->t_ref_ns));
		s32 tick_delta = (s32)(ltick - usb->ltick_ref);

		if (elapsed_ns > XLCAN_LTICK_RATE_MIN_NS && tick_delta > 0) {
			u64 sample = div_u64((u64)elapsed_ns, (u32)tick_delta);

			if (sample < XLCAN_LTICK_NS_MIN)
				sample = XLCAN_LTICK_NS_MIN;
			else if (sample > XLCAN_LTICK_NS_MAX)
				sample = XLCAN_LTICK_NS_MAX;
			usb->tick_ns_est = (u32)(((u64)usb->tick_ns_est *
					((1u << XLCAN_LTICK_EMA_SHIFT) - 1u) +
					sample) >> XLCAN_LTICK_EMA_SHIFT);
		}
	}
	usb->t_ref_ns = host_now;
	usb->ltick_ref = ltick;
	usb->ltick_valid = true;
	usb->ltick_resyncs++;
}

/* op 0x21: peek up to 16 records (20 B each) and deliver them as SKBs.
 * Return: record count n from the wire reply or -errno. ACK only when
 * every record of the identical stage has been delivered or already
 * deduplicated. The replica prevents loss and duplicates after NET_RX_DROP. */
static int xlcan_fw_rx_poll(struct xlcan_priv *priv)
{
	struct xlcan_usb *usb = priv->usb;
	u8 *reply = usb->reply_buf;
	struct sk_buff *skbs[XLCAN_RXQ_SLOTS] = { NULL };
	struct xlcan_priv *targets[XLCAN_RXQ_SLOTS] = { NULL };
	u8 dlcs[XLCAN_RXQ_SLOTS] = { 0 };
	ktime_t host_now = 0;
	bool ts_enabled = READ_ONCE(ltick_ts);
	int len, k, n, ret;

	len = xlcan_rx_xfer(priv);
	if (len < 0)
		return len;
	if (len < XLCAN_OP21_REPLY_HDR) {
		usb->rx_outstanding = false;
		return xlcan_reply_format_error(priv, XLCAN_OP_RX_POLL, len);
	}
	n = reply[8];
	if (n > XLCAN_RXQ_SLOTS ||
	    len != XLCAN_OP21_REPLY_HDR + n * XLCAN_REC_LEN ||
	    get_unaligned_le16(&reply[0]) != XLCAN_OP21_REPLY_MAGIC ||
	    get_unaligned_le16(&reply[2]) != 0 ||
	    get_unaligned_le32(&reply[4]) != usb->rx_outstanding_id) {
		usb->rx_outstanding = false;
		return xlcan_reply_format_error(priv, XLCAN_OP_RX_POLL, len);
	}

	if (!ts_enabled) {
		usb->ltick_valid = false;
	} else if (n > 0) {
		host_now = ktime_get_real();
	}

	/* A re-emission must be byte-identical to the open replica.
 * Channel/DLC errors turn RED before any allocation or delivery. */
	if (usb->rx_retry_valid && usb->rx_retry_n != n) {
		ret = -EPROTO;
		goto err_protocol;
	}
	for (k = 0; k < n; k++) {
		const u8 *rec = &reply[XLCAN_OP21_REPLY_HDR +
				      k * XLCAN_REC_LEN];
		struct xlcan_priv *target;
		u8 ch = rec[4];

		if (usb->rx_retry_valid &&
		    memcmp(rec, usb->rx_retry_records[k], XLCAN_REC_LEN) != 0) {
			ret = -EPROTO;
			goto err_protocol;
		}
		if (usb->rx_retry_valid && usb->rx_retry_delivered[k])
			continue;
		if (rec[7] > CAN_MAX_DLEN) {
			ret = -EPROTO;
			goto err_protocol;
		}
		if (ch >= usb->num_channels || !usb->channels[ch]) {
			usb->rx_foreign_ch++;
			ret = -EPROTO;
			goto err_protocol;
		}
		target = usb->channels[ch];
		targets[k] = target;
		if (!netif_running(target->netdev)) {
			ret = -ENETDOWN;
			goto err_protocol;
		}
	}

	/* Save a new stage as a replica before any error after partial
 * delivery can prevent the ACK. */
	if (!usb->rx_retry_valid && n > 0) {
		usb->rx_retry_n = n;
		usb->rx_retry_valid = true;
		memset(usb->rx_retry_delivered, 0,
		       sizeof(usb->rx_retry_delivered));
		for (k = 0; k < n; k++)
			memcpy(usb->rx_retry_records[k],
			       &reply[XLCAN_OP21_REPLY_HDR + k * XLCAN_REC_LEN],
			       XLCAN_REC_LEN);
	}

	/* Allocate and fill only records not yet delivered. */
	for (k = 0; k < n; k++) {
		const u8 *rec = &reply[XLCAN_OP21_REPLY_HDR +
				      k * XLCAN_REC_LEN];
		struct xlcan_priv *target = targets[k];
		struct can_frame *cf;
		struct sk_buff *skb;
		u32 id = get_unaligned_le32(&rec[8]);
		u8 ext = rec[5], rtr = rec[6], dlc = rec[7];

		if (usb->rx_retry_valid && usb->rx_retry_delivered[k])
			continue;
		skb = alloc_can_skb(target->netdev, &cf);
		if (!skb) {
			ret = -ENOMEM;
			goto err_free;
		}
		skbs[k] = skb;
		cf->can_id = id;
		if (ext)
			cf->can_id |= CAN_EFF_FLAG;
		if (rtr)
			cf->can_id |= CAN_RTR_FLAG;
		cf->can_dlc = dlc;
		dlcs[k] = dlc;
		memcpy(cf->data, &rec[12], CAN_MAX_DLEN);
		if (ts_enabled) {
			skb->tstamp = xc_ltick_to_ktime(usb,
					get_unaligned_le32(&rec[0]), host_now);
			skb->tstamp_type = SKB_CLOCK_REALTIME;
		}
	}

	for (k = 0; k < n; k++) {
		struct xlcan_priv *target = targets[k];
		struct sk_buff *skb;

		if (usb->rx_retry_valid && usb->rx_retry_delivered[k])
			continue;
		skb = skbs[k];
		if (!skb) {
			ret = -EIO;
			goto err_free;
		}
		ret = netif_rx(skb);
		/* netif_rx takes the SKB in both cases; only entries not yet
 * delivered may be freed below. */
		skbs[k] = NULL;
		if (ret != NET_RX_SUCCESS) {
			target->netdev->stats.rx_dropped++;
			ret = -ENOBUFS;
			goto err_free;
		}
		usb->rx_retry_delivered[k] = 1;
		target->netdev->stats.rx_packets++;
		target->netdev->stats.rx_bytes += dlcs[k];
		target->delivered_since_diag++;
	}
	if (ts_enabled && n > 0) {
		const u8 *last = &reply[XLCAN_OP21_REPLY_HDR +
					(n - 1) * XLCAN_REC_LEN];

		xc_ltick_resync(usb, get_unaligned_le32(&last[0]), host_now);
	}

	/* All records are now either newly delivered or proven to have been
 * deduplicated already. Only now does the next OUT ACK. */
	usb->rx_last_complete_id = usb->rx_outstanding_id;
	usb->rx_last_complete_valid = true;
	usb->rx_outstanding = false;
	usb->rx_retry_count = 0;
	usb->rx_retry_valid = false;
	usb->rx_retry_n = 0;
	memset(usb->rx_retry_delivered, 0,
	       sizeof(usb->rx_retry_delivered));
	return n;

err_protocol:
	usb->rx_outstanding = false;
	if (ret == -EPROTO)
		usb->need_drain = true;
	goto err_free;

err_free:
	for (k = 0; k < XLCAN_RXQ_SLOTS; k++)
		if (skbs[k])
			dev_kfree_skb(skbs[k]);
	return ret;
}

static void xlcan_emit_error(struct xlcan_priv *priv, canid_t error_class,
			     u8 data0, u8 data1, u8 data2, u8 data3)
{
	struct can_frame *cf;
	struct sk_buff *skb = alloc_can_err_skb(priv->netdev, &cf);

	if (!skb)
		return;
	cf->can_id |= error_class;
	cf->can_dlc = CAN_ERR_DLC;
	cf->data[0] = data0;
	cf->data[1] = data1;
	cf->data[2] = data2;
	cf->data[3] = data3;
	netif_rx(skb);
}

static u8 xlcan_error_level(u8 err)
{
	if (err > 127)
		return 2;       /* error-passive */
	if (err > 95)
		return 1;       /* error-warning */
	return 0;               /* error-active */
}

/* ECC.4 = 1 means RX, 0 means TX. The Linux UAPI has no
 * CAN_ERR_PROT_DIR: CAN_ERR_PROT_TX is the standards-compliant TX marker.
 * CRC/ACK/intermission are mapped via their LOC values. */
static void xlcan_emit_bus_error(struct xlcan_priv *priv, u8 ecc)
{
	canid_t error_class = CAN_ERR_BUSERROR | CAN_ERR_PROT;
	u8 type = CAN_ERR_PROT_UNSPEC;
	u8 location = ecc & 0x0F;       /* ECC.3..0: bit position */

	switch ((ecc >> 5) & 0x07) {
	case 1:
		type = CAN_ERR_PROT_BIT;
		break;
	case 2:
		type = CAN_ERR_PROT_FORM;
		break;
	case 3:
		type = CAN_ERR_PROT_STUFF;
		break;
	case 4:
		location = CAN_ERR_PROT_LOC_CRC_SEQ;
		break;
	case 5:
		location = CAN_ERR_PROT_LOC_ACK;
		error_class |= CAN_ERR_ACK;
		break;
	case 6:
		location = CAN_ERR_PROT_LOC_INTERM;
		break;
	default:
		break;
	}
	if (!(ecc & 0x10))
		type |= CAN_ERR_PROT_TX;
	xlcan_emit_error(priv, error_class, 0, 0, type, location);
}

/* FW >= 0.8 knows exactly one diagnostic format: status 0, declared
 * 42 B payload, and 58 B actually received in total. */
static bool xlcan_diag_reply_valid(const u8 *reply, int len)
{
	return len == XLCAN_REPLY_HDR + XLCAN_DIAG_LEN &&
	       get_unaligned_le32(&reply[12]) == XLCAN_DIAG_LEN &&
	       reply[2] == 0;
}

/* Invalidate the snapshot independently of the getter reader. */
static void xlcan_diag_invalidate(struct xlcan_priv *priv)
{
	write_seqcount_begin(&priv->diag_seq);
	WRITE_ONCE(priv->diag_valid, false);
	write_seqcount_end(&priv->diag_seq);
}

/* Error counters and berr transitions: the first valid 42 B reply
 * only defines the baseline and generates no historical error frames. */
static void xlcan_diag_apply_errors(struct xlcan_priv *priv, u8 *reply)
{
	u8 txerr = reply[XLCAN_REPLY_HDR + XLCAN_DIAG_TXERR];
	u8 rxerr = reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RXERR];
	u8 ecc = reply[XLCAN_REPLY_HDR + XLCAN_DIAG_LAST_ECC];
	u8 alc = reply[XLCAN_REPLY_HDR + XLCAN_DIAG_LAST_ALC];
	u32 bus_error = get_unaligned_le32(&reply[XLCAN_REPLY_HDR +
					     XLCAN_DIAG_BUS_ERROR_COUNT]);
	u32 arb_lost = get_unaligned_le32(&reply[XLCAN_REPLY_HDR +
					    XLCAN_DIAG_ARB_LOST_COUNT]);
	u32 overrun = get_unaligned_le32(&reply[XLCAN_REPLY_HDR +
					    XLCAN_DIAG_OVERRUN_COUNT]);
	u8 tx_level = xlcan_error_level(txerr);
	u8 rx_level = xlcan_error_level(rxerr);

	if (!priv->fw_v4_seen) {
		priv->fw_bus_error = bus_error;
		priv->fw_arb_lost = arb_lost;
		priv->fw_overrun = overrun;
		priv->fw_v4_seen = true;
	} else {
		u32 bus_delta = bus_error - priv->fw_bus_error;
		u32 arb_delta = arb_lost - priv->fw_arb_lost;
		u32 overrun_delta = overrun - priv->fw_overrun;

		priv->fw_bus_error = bus_error;
		priv->fw_arb_lost = arb_lost;
		priv->fw_overrun = overrun;
		if (bus_delta)
			xlcan_emit_bus_error(priv, ecc);
		if (arb_delta)
			/* UAPI: CAN_ERR_LOSTARB bit position in data[0]. */
			xlcan_emit_error(priv, CAN_ERR_LOSTARB,
					 alc, 0, 0, 0);
		if (overrun_delta)
			xlcan_emit_error(priv, CAN_ERR_CRTL, 0,
					 CAN_ERR_CRTL_RX_OVERFLOW, 0, 0);
	}

	if (!priv->fw_berr_seen) {
		priv->fw_tx_level = tx_level;
		priv->fw_rx_level = rx_level;
		priv->fw_berr_seen = true;
	} else {
		u8 crtl = 0;

		if (tx_level > priv->fw_tx_level) {
			if (priv->fw_tx_level < 1)
				crtl |= CAN_ERR_CRTL_TX_WARNING;
			if (tx_level > 1 && priv->fw_tx_level < 2)
				crtl |= CAN_ERR_CRTL_TX_PASSIVE;
		}
		if (rx_level > priv->fw_rx_level) {
			if (priv->fw_rx_level < 1)
				crtl |= CAN_ERR_CRTL_RX_WARNING;
			if (rx_level > 1 && priv->fw_rx_level < 2)
				crtl |= CAN_ERR_CRTL_RX_PASSIVE;
		}
		if (crtl)
			xlcan_emit_error(priv, CAN_ERR_CRTL, 0, crtl, 0, 0);
		priv->fw_tx_level = tx_level;
		priv->fw_rx_level = rx_level;
	}
	write_seqcount_begin(&priv->diag_seq);
	priv->fw_txerr = txerr;
	priv->fw_rxerr = rxerr;

	switch (reply[XLCAN_REPLY_HDR + XLCAN_DIAG_ERR]) {
	case 0:
		if (txerr > 127 || rxerr > 127)
			priv->diag_state = CAN_STATE_ERROR_PASSIVE;
		else if (txerr > 95 || rxerr > 95)
			priv->diag_state = CAN_STATE_ERROR_WARNING;
		else
			priv->diag_state = CAN_STATE_ERROR_ACTIVE;
		break;
	case 1:
		priv->diag_state = CAN_STATE_ERROR_PASSIVE;
		break;
	case 2:
		priv->diag_state = CAN_STATE_BUS_OFF;
		break;
	default:
		priv->diag_state = CAN_STATE_MAX;
		break;
	}
	/* The snapshot is complete only after state and both counters. */
	WRITE_ONCE(priv->diag_valid, true);
	write_seqcount_end(&priv->diag_seq);
}

/* Apply op 0x46: ring overrun (FW rx counter delta vs. delivered
 * frames), bus-off events, last_tx_rc error counting. */
static void xlcan_diag_apply(struct xlcan_priv *priv)
{
	u8 *reply = priv->usb->reply_buf;
	struct can_frame *cf;
	struct sk_buff *skb;
	u32 tx, rx, busoff, lost;
	s32 last_txrc, rx_delta, bo_delta;
	u8 channel = priv->ch;
	int len;

	dev_dbg(&priv->usb->intf->dev,
		"RX-URB submitted=%u timeouts=%u foreign_ch=%u "
		"ltick_hz=%lu resyncs=%llu\n",
		priv->usb->rx_urb_submitted, priv->usb->rx_urb_timeouts,
		priv->usb->rx_foreign_ch,
		(unsigned long)((NSEC_PER_SEC + priv->usb->tick_ns_est / 2) /
				priv->usb->tick_ns_est),
		(unsigned long long)priv->usb->ltick_resyncs);
	len = xlcan_xfer(priv, XLCAN_OP_DIAG, &channel, 1,
			 reply, XLCAN_REPLY_CAP);
	if (len < 0) {
		xlcan_diag_invalidate(priv);
		return;
	}
	if (!xlcan_diag_reply_valid(reply, len)) {
		xlcan_diag_invalidate(priv);
		xlcan_reply_format_error(priv, XLCAN_OP_DIAG, len);
		return;
	}

	tx = get_unaligned_le32(&reply[XLCAN_REPLY_HDR + XLCAN_DIAG_TXCNT]);
	rx = get_unaligned_le32(&reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RXCNT]);
	busoff = get_unaligned_le32(&reply[XLCAN_REPLY_HDR +
					  XLCAN_DIAG_BUSOFFCNT]);
	last_txrc = (s32)get_unaligned_le32(&reply[XLCAN_REPLY_HDR +
						   XLCAN_DIAG_LAST_TXRC]);

	/* M4 error frames; the following M2 bus-off path remains unchanged. */
	xlcan_diag_apply_errors(priv, reply);

	if (!priv->fw_seen) {
		priv->fw_tx = tx;
		priv->fw_rx = rx;
		priv->fw_busoff = busoff;
		priv->fw_seen = true;
		/* Frames before this baseline do not belong to the next
 * delta interval and must not be counted. */
		priv->delivered_since_diag = 0;
		return;
	}
	rx_delta = (s32)(rx - priv->fw_rx);
	bo_delta = (s32)(busoff - priv->fw_busoff);
	priv->fw_tx = tx;
	priv->fw_rx = rx;
	priv->fw_busoff = busoff;

	/* Ring overrun: the FW received more frames than we have delivered since
 * the last diagnostic (its ring overwrites the oldest).
 * Difference = lost frames. */
	if (rx_delta > 0 &&
	    (u32)rx_delta > priv->delivered_since_diag) {
		lost = (u32)rx_delta - priv->delivered_since_diag;
		priv->netdev->stats.rx_dropped += lost;
		if (lost > XLCAN_RXQ_SLOTS)
			dev_warn_ratelimited(&priv->usb->intf->dev,
				"RX-Ring-Ueberlauf: %u verloren "
				"(fw_rx +%d, geliefert %u, ring h/t/u %u/%u/%u)\n",
				lost, rx_delta, priv->delivered_since_diag,
				reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING],
				reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING + 1],
				reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING + 2]);
	}
	/* Traffic visibility: one line per diagnostic cycle with traffic */
	if (rx_delta > 0)
		dev_info_ratelimited(&priv->usb->intf->dev,
			"STATS fw_rx=%u (+%d) geliefert=%u verloren=%u "
			"ring h/t/u=%u/%u/%u\n",
			rx, rx_delta, priv->delivered_since_diag,
			(rx_delta > (s32)priv->delivered_since_diag) ?
			(u32)rx_delta - priv->delivered_since_diag : 0u,
			reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING],
			reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING + 1],
			reply[XLCAN_REPLY_HDR + XLCAN_DIAG_RING + 2]);
	priv->delivered_since_diag = 0;

	if (bo_delta > 0) {
		priv->netdev->stats.tx_errors += bo_delta;
		skb = alloc_can_err_skb(priv->netdev, &cf);
		if (skb) {
			cf->can_id |= CAN_ERR_BUSOFF;
			netif_rx(skb);
		}
		/* v0.2: transition netdev to BUS_OFF state (the core
 * stops the TX queue; with restart_ms set, the core schedules
 * auto-restart, otherwise it happens via
 * "ip link set can0 type can restart"). do_set_mode(CAN_
 * MODE_START) performs the proven full 0x25 re-init.
 * With FW >= v0.3 (NOTIFY policy), the FW no longer heals
 * itself; the host is the only driver of recovery.
 * Older FW still self-heals (the state message is then conservative). */
		if (netif_running(priv->netdev) &&
		    priv->can.state != CAN_STATE_BUS_OFF) {
			dev_warn(&priv->usb->intf->dev,
				 "CAN Bus-Off (#%u) - Interface BUS_OFF, restart_ms=%d\n",
				 busoff, priv->can.restart_ms);
			can_bus_off(priv->netdev);
		} else {
			dev_warn_ratelimited(&priv->usb->intf->dev,
					     "CAN Bus-Off #%u\n", busoff);
		}
	}
	/* last_tx_rc: -1000 is the FW sentinel "no TX yet" (not
 * an error). Count real negative results per value only ONCE
 * (not again every second). */
	if (last_txrc < 0 && last_txrc != XLCAN_FW_TXRC_NOTRUN &&
	    last_txrc != priv->fw_last_txrc) {
		priv->netdev->stats.tx_errors++;
		dev_warn_ratelimited(&priv->usb->intf->dev,
			"FW meldet Sende-Fehler last_tx_rc=%d\n",
			last_txrc);
	}
	priv->fw_last_txrc = last_txrc;
}

/* ---- Worker kthread ----------------------------------------------------- */

/* Busy sleep after a TX based on a classic frame time (~130 bits).
 * The actual FW capacity gate is the independent 25 ms next_tx;
 * this short sleep does not slow down the subsequent RX poll. */
static unsigned int xlcan_tx_gap_ms(struct xlcan_priv *priv)
{
	u32 br = priv->cur_bitrate ?: 500000;
	u64 us = (u64)XLCAN_TX_FRAME_BITS * USEC_PER_SEC;

	do_div(us, br);
	return max_t(u64, 1, DIV_ROUND_UP_ULL(us, USEC_PER_MSEC));
}

static int xlcan_worker(void *data)
{
	struct xlcan_priv *io = data;
	struct xlcan_usb *usb = io->usb;
	unsigned int idle_exp = 0;

	while (!kthread_should_stop()) {
		int tx = 0, rx = 0, drains, ret2;
		unsigned int tx_gap = fast_poll_ms;
		bool any_running = false, busy;

		for (unsigned int i = 0; i < usb->num_channels; i++) {
			struct xlcan_priv *priv = usb->channels[i];
			if (priv && netif_running(priv->netdev))
				any_running = true;
		}
		if (!any_running) {
			msleep_interruptible(100);
			continue;
		}

		mutex_lock(&usb->cmd_lock);

		/* Both TX queues are serviced per cycle. The channels
 * share this worker and its poll cycles; USB access remains serialized.
 * A transport error pauses only the affected channel,
 * not the other. */
		for (unsigned int i = 0; i < usb->num_channels; i++) {
			struct xlcan_priv *priv = usb->channels[i];
			struct net_device *ndev;
			int budget;

			if (!priv || !netif_running(priv->netdev))
				continue;
			ndev = priv->netdev;
			budget = XLCAN_TX_PER_CYCLE;
			while (budget-- > 0) {
				struct sk_buff *skb;
				struct can_frame *cf;
				unsigned char *tries;
				int ret;

				/* 0x46 contains no SR.TBS; hence the alternative
 * minimum pacing. Until it expires, the frame remains in the
 * queue. No msleep under cmd_lock: RX and the other
 * channel continue to be serviced in the following cycles. */
				if (time_before(jiffies, priv->next_tx))
					break;
				skb = skb_dequeue(&priv->txq);
				if (!skb)
					break;
				cf = (struct can_frame *)skb->data;
				tries = (unsigned char *)skb->cb;
				ret = xlcan_fw_tx(priv, cf);
				if (ret == 0) {
					/* tx_packets counts successfully parsed submissions,
 * not real transmission success. The latter remains visible via
 * 0x46 last_tx_rc and xlcan_diag_apply(). */
					ndev->stats.tx_packets++;
					ndev->stats.tx_bytes += cf->can_dlc;
					priv->next_tx = jiffies +
						msecs_to_jiffies(XLCAN_TX_PACING_MS);
					/* Driver does NO local echo. The device's own TX appears in its own socket
 * via CAN core local loopback (SocketCAN standard, always active).
 * Additionally, with HW loopback active (0x25 bit 2), the FW returns the
 * frame as an RX record — candump then shows 2x. Correct
 * SocketCAN behavior (kernel echo + HW echo), proven 2026-12-26:
 * probe ON=1x, probe OFF=0x, driver ON=2x, driver OFF=1x. */
					dev_kfree_skb(skb);
					tx++;
					tx_gap = xlcan_tx_gap_ms(priv);
					/* At most one outstanding 0x23 per channel and
 * cycle; the 25 ms gate applies from this reply. */
					break;
				} else if (ret == -EPROTO && !priv->usb->need_drain) {
					/* Only FW status 2 is a parse reject. -EPROTO
 * with need_drain is a reply desync and goes through
 * the finite transport retry chain below. */
					ndev->stats.tx_dropped++;
					dev_kfree_skb(skb);
				} else {
					/* After every transport error, quarantine first:
 * late replies could otherwise satisfy the retry
 * by echoing the same op.
 * Retries are also subject to the 25 ms gate. */
					priv->usb->need_drain = true;
					priv->next_tx = jiffies +
						msecs_to_jiffies(XLCAN_TX_PACING_MS);
					/* Finite transport retry chain; the next
 * transfer drains before resending. */
					if (++(*tries) < 5)
						skb_queue_head(&priv->txq, skb);
					else {
						ndev->stats.tx_errors++;
						dev_kfree_skb(skb);
					}
					ndev->stats.tx_fifo_errors++;
					/* Leave only this channel loop. */
					break;
				}
			}
		}

		/* Exactly one common RX stream per drain round. The function
 * distributes the records and increments delivered_since_diag on each
 * target netdev, not on transport context CH0. */
		rx = 0;
		for (drains = 0; drains < 4; drains++) {
			ret2 = xlcan_fw_rx_poll(io);
			if (ret2 == -ETIMEDOUT)
				break;
			if (ret2 < 0) {
				dev_err_ratelimited(&usb->intf->dev,
					"RX-Poll-Fehler: %d\n", ret2);
				break;
			}
			rx += ret2;
			if (ret2 < XLCAN_RXQ_SLOTS)
				break;
		}

		/* Each active channel has its own baselines and its own
 * diagnostic cycle; the USB request itself remains serialized. */
		for (unsigned int i = 0; i < usb->num_channels; i++) {
			struct xlcan_priv *priv = usb->channels[i];

			if (!priv || !netif_running(priv->netdev))
				continue;
			if (time_after(jiffies, priv->next_diag)) {
				priv->next_diag = jiffies +
					msecs_to_jiffies(diag_interval_ms);
				xlcan_diag_apply(priv);
			}
		}
		mutex_unlock(&usb->cmd_lock);

		busy = tx > 0 || rx > 0;
		for (unsigned int i = 0; i < usb->num_channels; i++) {
			struct xlcan_priv *priv = usb->channels[i];
			if (priv && netif_running(priv->netdev) &&
			    !skb_queue_empty(&priv->txq))
				busy = true;
		}
		if (busy) {
			idle_exp = 0;
			msleep_interruptible(tx > 0 ? tx_gap : fast_poll_ms);
		} else {
			/* Idle backoff and 10 ms cap remain unchanged. */
			if (idle_exp < idle_poll_ms)
				idle_exp = idle_exp ? idle_exp * 2 : 1;
			msleep_interruptible(min(idle_exp,
						 XLCAN_IDLE_WAKE_CAP_MS));
		}
	}
	return 0;
}

/* ---- Netdev operations -------------------------------------------------- */

static int xlcan_do_set_mode(struct net_device *ndev, enum can_mode mode);

static int xlcan_ndo_open(struct net_device *ndev)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	struct xlcan_usb *usb = priv->usb;
	int ret;

	/* open_candev() and the FW config remain under worker_lock: disconnect
 * can neither stop the worker nor free usb/priv during startup. The
 * worker is serialized by cmd_lock. */
	mutex_lock(&usb->worker_lock);
	if (usb->disconnecting || !usb->worker) {
		mutex_unlock(&usb->worker_lock);
		return -ENODEV;
	}
	ret = open_candev(ndev);
	if (ret) {
		mutex_unlock(&usb->worker_lock);
		return ret;
	}

	/* Kernel 7.0 has no can_start(): open_candev() does not call the mode
 * callback. Every interface-up therefore explicitly restarts the FW with 0x25
 * (counter clear and bitrate) and sets channel_up only after
 * success. A failed start must not be an operational interface-up. */
	ret = xlcan_do_set_mode(ndev, CAN_MODE_START);
	if (ret) {
		/* A failed restart also ends the old
 * start history: afterwards UNKNOWN instead of misleading STOPPED. */
		priv->channel_up = false;
		netif_stop_queue(ndev);
		close_candev(ndev);
		mutex_unlock(&usb->worker_lock);
		return ret;
	}
	netif_start_queue(ndev);
	wake_up_process(usb->worker);
	mutex_unlock(&usb->worker_lock);
	return 0;
}

static int xlcan_ndo_stop(struct net_device *ndev)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	struct sk_buff *skb;
	int ret;

	netif_stop_queue(ndev);
	while ((skb = skb_dequeue(&priv->txq)))
		dev_kfree_skb(skb);
	/* Kernel 7.0: close_candev() calls neither can_stop() nor MODE_STOP.
 * Stop remains host-side without 0x25; diag invalidation remains
 * in the STOP branch. An error must not abort the stop. */
	ret = xlcan_do_set_mode(ndev, CAN_MODE_STOP);
	if (ret)
		netdev_err(ndev, "CAN MODE_STOP fehlgeschlagen: %d\n", ret);
	close_candev(ndev);
	return 0;
}

static netdev_tx_t xlcan_ndo_start_xmit(struct sk_buff *skb,
					struct net_device *ndev)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	struct xlcan_usb *usb = priv->usb;

	if (can_dropped_invalid_skb(ndev, skb))
		return NETDEV_TX_OK;
	if (skb->len != sizeof(struct can_frame)) {
		dev_kfree_skb(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}

	/* Queue and wakeup are serialized against xlcan_worker_stop():
 * after the stop, no frame can wait on a dead worker
 * and no wake_up_process() can hit a freed task_struct. */
	mutex_lock(&usb->worker_lock);
	if (usb->disconnecting || !usb->worker ||
	    skb_queue_len(&priv->txq) >= XLCAN_TXQ_MAX) {
		mutex_unlock(&usb->worker_lock);
		dev_kfree_skb(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	/* The worker uses the first cb byte as a finite retry counter. */
	*(unsigned char *)skb->cb = 0;
	skb_queue_tail(&priv->txq, skb);
	wake_up_process(usb->worker);
	mutex_unlock(&usb->worker_lock);
	return NETDEV_TX_OK;
}

static int xlcan_do_set_mode(struct net_device *ndev, enum can_mode mode)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	int ret = 0;

	switch (mode) {
	case CAN_MODE_START:
		ret = xlcan_validate_ctrlmode(priv, priv->cur_bitrate ?: 500000);
		if (ret)
			return ret;
		mutex_lock(&priv->usb->cmd_lock);
		/* Values from the previous run phase are no longer current after re-init;
 * cmd_lock also serializes the seqcount writer. */
		xlcan_diag_invalidate(priv);
		ret = xlcan_fw_config(priv, priv->cur_bitrate ?: 500000);
		mutex_unlock(&priv->usb->cmd_lock);
		if (ret) {
			netdev_err(ndev,
				   "op 0x25 (START) fehlgeschlagen: %d\n",
				   ret);
			return ret;
		}
		priv->channel_up = true;
		netif_wake_queue(ndev);
		break;
	case CAN_MODE_STOP:
		mutex_lock(&priv->usb->cmd_lock);
		xlcan_diag_invalidate(priv);
		mutex_unlock(&priv->usb->cmd_lock);
		/* v0.1 limit (documented): stop acts ONLY host-side.
 * op 0x25 has no "off" - the CAN controller remains
 * on-bus. Flags bit 1 has controlled the bus-off
 * policy since FW v0.3, not the stop. */
		netif_stop_queue(ndev);
		break;
	default:
		ret = -EOPNOTSUPP;
	}
	return ret;
}

static int xlcan_do_set_bittiming(struct net_device *ndev)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	u32 bitrate = priv->can.bittiming.bitrate;
	int ret = 0;

	ret = xlcan_validate_ctrlmode(priv, bitrate);
	if (ret)
		return ret;

	/* v0.1: we pass the NOMINAL bitrate to the FW, which
 * derives BTR0/BTR1 from 8 MHz itself (can_init_channel).
 * Same bitrate, possibly different sample point (FW choice) -
 * documented limit; FW extension with use_raw_btr is planned for
 * phase 2 (can_config_t already has the fields). */
	priv->cur_bitrate = bitrate;
	if (priv->channel_up && netif_running(ndev)) {
		mutex_lock(&priv->usb->cmd_lock);
		/* This 0x25 re-init also invalidates the previous snapshot. */
		xlcan_diag_invalidate(priv);
		ret = xlcan_fw_config(priv, bitrate);
		mutex_unlock(&priv->usb->cmd_lock);
	}
	return ret;
}

/* channel_up means "op 0x25 succeeded", not "netdev is running".
 * Only the combination with netif_running() is the active channel. Thus
 * after a deliberate stop, channel_up remains as history for STOPPED. */
static bool xlcan_channel_active(struct xlcan_priv *priv)
{
	return priv->channel_up && netif_running(priv->netdev);
}

/* IFLA_CAN_BERR_COUNTER: SJA1000 TXERR/RXERR, 0..255. Basis for
 * "ip -details" (ERROR-ACTIVE/-WARNING/-PASSIVE, BUS_OFF). */
static int xlcan_do_get_berr_counter(const struct net_device *ndev,
				     struct can_berr_counter *bec)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	unsigned int seq;
	u8 txerr, rxerr;
	bool valid;

	if (!xlcan_channel_active(priv))
		/* No invented zero values for inactive channels. */
		return -EOPNOTSUPP;

	/* Only the poller snapshot; never URB sync or sleep here. */
	do {
		seq = read_seqcount_begin(&priv->diag_seq);
		valid = READ_ONCE(priv->diag_valid);
		txerr = READ_ONCE(priv->fw_txerr);
		rxerr = READ_ONCE(priv->fw_rxerr);
	} while (read_seqcount_retry(&priv->diag_seq, seq));

	if (!valid)
		return -ENODATA;
	bec->txerr = txerr;
	bec->rxerr = rxerr;
	return 0;
}

static int xlcan_do_get_state(const struct net_device *ndev,
			      enum can_state *state)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	enum can_state diag_state;
	unsigned int seq;
	bool valid;

	if (!xlcan_channel_active(priv)) {
		/* The UAPI has no CAN_STATE_UNKNOWN. CAN_STATE_MAX is the
 * unknown sentinel; after a successful start, the
 * channel is instead proven to be deliberately stopped. */
		*state = priv->channel_up ? CAN_STATE_STOPPED : CAN_STATE_MAX;
		return 0;
	}

	do {
		seq = read_seqcount_begin(&priv->diag_seq);
		valid = READ_ONCE(priv->diag_valid);
		diag_state = READ_ONCE(priv->diag_state);
	} while (read_seqcount_retry(&priv->diag_seq, seq));

	if (!valid) {
		*state = CAN_STATE_MAX;
		return -ENODATA;
	}
	*state = diag_state;
	return 0;
}

static const struct net_device_ops xlcan_netdev_ops = {
	.ndo_open		= xlcan_ndo_open,
	.ndo_stop		= xlcan_ndo_stop,
	.ndo_start_xmit	= xlcan_ndo_start_xmit,
	/* .ndo_change_mtu: omitted since Kernel ~7.0 (can_change_mtu()
 * was removed); the netdev core performs the CAN_MTU/CANFD_MTU check
 * via min_mtu/max_mtu, which alloc_candev sets. */
};

/* SJA1000 @ 8 MHz - identical to the gs-usb BT_CONST reply, which
 * was verified in ep0_probe.c against the mainline layout (tseg1
 * 1..16, tseg2 1..8, sjw 1..4, brp 1..64, brp_inc 1). */
static const struct can_bittiming_const xlcan_bittiming_const = {
	.name			= KBUILD_MODNAME,
	.tseg1_min		= 1,
	.tseg1_max		= 16,
	.tseg2_min		= 1,
	.tseg2_max		= 8,
	.sjw_max		= 4,
	.brp_min		= 1,
	.brp_max		= 64,
	.brp_inc		= 1,
};

/* ---- USB glue ----------------------------------------------------------- */

static int xlcan_attach_endpoints(struct usb_interface *intf)
{
	const struct usb_host_interface *alts = intf->cur_altsetting;
	int i, n_out = 0, n_in = 0;

	for (i = 0; i < alts->desc.bNumEndpoints; i++) {
		const struct usb_endpoint_descriptor *ep =
			&alts->endpoint[i].desc;

		if (usb_endpoint_is_bulk_out(ep) &&
		    ep->bEndpointAddress == XLCAN_EP_OUT)
			n_out++;
		else if (usb_endpoint_is_bulk_in(ep) &&
			 ep->bEndpointAddress == XLCAN_EP_IN)
			n_in++;
	}
	return (n_out == 1 && n_in == 1) ? 0 : -ENODEV;
}

/* New ops and TX wakeups see disconnecting/NULL from here. Since every
 * wake_up_process() occurs under worker_lock, no caller can still use the
 * old task_struct while kthread_stop() frees it.
 * The lock is deliberately released again before waiting for the worker. */
static void xlcan_worker_stop(struct xlcan_usb *usb)
{
	struct task_struct *worker;

	mutex_lock(&usb->worker_lock);
	usb->disconnecting = true;
	worker = usb->worker;
	usb->worker = NULL;
	mutex_unlock(&usb->worker_lock);
	if (worker)
		kthread_stop(worker);
}

static int xlcan_probe(struct usb_interface *intf,
		       const struct usb_device_id *id)
{
	struct usb_device *udev = interface_to_usbdev(intf);
	struct net_device *ndev;
	struct xlcan_priv *priv;
	struct xlcan_usb *usb;
	char ident[80];
	unsigned fw_major = 0, fw_minor = 0;
	unsigned int i;
	int ident_fields;
	unsigned int registered = 0;
	int ret;

	if (intf->cur_altsetting->desc.bInterfaceNumber != XLCAN_IFACE)
		return -ENODEV;

	/* GATE 1: active USB configuration. The boot code runs in
 * Config 1, our FW in Config 2 (proven USB protocol facts).
 * Config change ONLY as an async request from probe (v0.1q)
 * and ONLY on the BOOT CODE before FW start: fwloader proves
 * 1->2 on the boot code as the established path (open_device()
 * always normalizes to 2); set_configuration on the
 * RUNNING FW remains forbidden (m-chain wedge proof).
 * Reason: the FW load must run in a Config 2 session,
 * because the started FW services Config 2 endpoints WITHOUT
 * re-enumeration (fwloader requery proof; v0.1n/p ran
 * in Config 1 => device unresponsive after start). */
	if (!udev->actconfig ||
	    udev->actconfig->desc.bConfigurationValue != XLCAN_CFG_REQUIRED) {
		int cfg = udev->actconfig ?
			udev->actconfig->desc.bConfigurationValue : -1;

		if (cfg == 1 && fw_load) {
			/* Kernel >= 7.0: signature without struct usb_driver. */
			ret = usb_driver_set_configuration(udev, 2);
			if (ret == 0)
				dev_info(&intf->dev,
					 "Bootcode in Config 1: Umschaltung auf Config 2 angefordert, FW-Load folgt\n");
			else
				dev_err(&intf->dev,
					"Config-Wechsel auf 2 fehlgeschlagen: %d\n",
					ret);
		} else {
			dev_info(&intf->dev,
				 "aktive USB-Config %d != 2 - kein Bind\n", cfg);
		}
		return -ENODEV;
	}

	/* Config 2 active: if the BOOT CODE is running here (FW missing after
 * replug), load openfw NOW - a fwloader-equivalent
 * session entirely in Config 2 (v0.1q). Afterwards we bind
 * in the SAME probe: no re-enumeration needed. */
	if (fw_load) {
		ret = xlcan_boot_mode(intf);
		if (ret == 1) {
			dev_info(&intf->dev,
				 "Bootcode in Config 2: lade openfw\n");
			ret = xlcan_boot_load(intf);
			if (ret) {
				dev_err(&intf->dev,
					"FW-Load fehlgeschlagen: %d - kein Bind\n",
					ret);
				return -ENODEV;
			}
			/* USB re-init of the FW: the first exchange
 * can be lost due to toggle parity
 * (fwloader proof) - short pause. */
			msleep(250);
		} else if (ret < 0) {
			dev_info(&intf->dev,
				 "Boot-Check ohne Antwort (%d) - normaler Ident-Dialog entscheidet\n",
				 ret);
		}
	}
	ret = xlcan_attach_endpoints(intf);
	if (ret) {
		dev_err(&intf->dev,
			"EP 0x%02X/0x%02X nicht gefunden\n",
			XLCAN_EP_OUT, XLCAN_EP_IN);
		return ret;
	}

	usb = kzalloc(sizeof(*usb), GFP_KERNEL);
	if (!usb)
		return -ENOMEM;
	usb->udev = udev;
	usb->intf = intf;
	usb->num_channels = 2;
	mutex_init(&usb->cmd_lock);
	mutex_init(&usb->worker_lock);
	usb->tick_ns_est = NSEC_PER_SEC / XLCAN_LTICK_DEFAULT_HZ;
	init_completion(&usb->rx_done);
	usb->rx_cmd_urb = usb_alloc_urb(0, GFP_KERNEL);
	if (!usb->rx_cmd_urb) {
		ret = -ENOMEM;
		goto err_usb;
	}
	usb->rx_reply_urb = usb_alloc_urb(0, GFP_KERNEL);
	if (!usb->rx_reply_urb) {
		ret = -ENOMEM;
		goto err_usb;
	}

	/* CH0 is needed as transport context before the ident dialog.
 * CH1 is allocated only after the FW gate (>= 0.20) has passed. */
	ndev = alloc_candev(sizeof(struct xlcan_priv), 0);
	if (!ndev) {
		ret = -ENOMEM;
		goto err_usb;
	}
	priv = netdev_priv(ndev);
	priv->usb = usb;
	priv->netdev = ndev;
	priv->ch = 0;
	priv->fw_last_txrc = XLCAN_FW_TXRC_NOTRUN;
	skb_queue_head_init(&priv->txq);
	usb->channels[0] = priv;
	usb_set_intfdata(intf, usb);

	/* GATE 2: ident dialog (op 0x33). Same VID/PID for boot code
 * and FW - bind only if OUR FW responds. With retry:
 * immediately after FW start, the first exchange can be lost
 * (USB re-init, toggle parity; fwloader requery 4x). */
	for (int ident_try = 0; ; ident_try++) {
		mutex_lock(&usb->cmd_lock);
		/* xlcan_xfer() drains on need_drain and aborts on a
 * failed drain before a new command is sent. */
		ret = xlcan_fw_ident(priv, ident, sizeof(ident));
		mutex_unlock(&usb->cmd_lock);
		if (ret == 0 || ident_try >= 3)
			break;
		msleep(250);
	}
	if (ret) {
		dev_info(&intf->dev,
			 "op 0x33 ohne gueltige Antwort (%d) - kein Bind\n",
			 ret);
		ret = -ENODEV;
		goto err_usb;
	}
	if (strncmp(ident, XLCAN_IDENT_PREFIX, XLCAN_IDENT_PREFIX_LEN)) {
		dev_info(&intf->dev,
			 "Ident '%s' ist nicht openfw - kein Bind\n",
			 ident);
		ret = -ENODEV;
		goto err_usb;
	}

	/* Prefix gate passed: now check the protocol minimum
 * FW >= 0.20 fail-closed. Only permissible suffix: "-selftest".
 * Older FW does not speak the new OP 0x21 format and is
 * explicitly not supported. */
	ident_fields = sscanf(ident, "openfw cancase-openfw v%u.%u",
			      &fw_major, &fw_minor);
	if (ident_fields != 2 || !xlcan_fw_version_token_valid(ident)) {
		dev_err(&intf->dev,
			"FW-Ident '%s' ohne parsebare Version: xlcan 0.20 benoetigt "
			"FW >= v0.20 (OP21 Peek+ACK), bitte /lib/firmware aktualisieren\n",
			ident);
		ret = -ENODEV;
		goto err_usb;
	}
	if (fw_major == 0 && fw_minor < 20) {
		dev_err(&intf->dev,
			"FW v%u.%u zu alt: xlcan 0.20 benoetigt FW >= v0.20 "
			"(OP21 Peek+ACK), bitte /lib/firmware aktualisieren\n",
			fw_major, fw_minor);
		ret = -ENODEV;
		goto err_usb;
	}
	dev_info(&intf->dev, "FW v%u.%u, 2 Kanaele, bin-TX\n",
		 fw_major, fw_minor);

	for (i = 0; i < usb->num_channels; i++) {
		if (i > 0) {
			ndev = alloc_candev(sizeof(struct xlcan_priv), 0);
			if (!ndev) {
				ret = -ENOMEM;
				goto err_usb;
			}
			priv = netdev_priv(ndev);
			priv->usb = usb;
			priv->netdev = ndev;
			priv->ch = i;
			priv->fw_last_txrc = XLCAN_FW_TXRC_NOTRUN;
			skb_queue_head_init(&priv->txq);
			usb->channels[i] = priv;
		}
		priv = usb->channels[i];
		ndev = priv->netdev;
		seqcount_init(&priv->diag_seq);
		ndev->netdev_ops = &xlcan_netdev_ops;
		priv->can.bittiming_const = &xlcan_bittiming_const;
		priv->can.do_set_bittiming = xlcan_do_set_bittiming;
		priv->can.do_set_mode = xlcan_do_set_mode;
		priv->can.do_get_state = xlcan_do_get_state;
		priv->can.do_get_berr_counter = xlcan_do_get_berr_counter;
		priv->can.ctrlmode_supported = CAN_CTRLMODE_LISTENONLY |
					       CAN_CTRLMODE_BERR_REPORTING |
					       CAN_CTRLMODE_LOOPBACK |
					       CAN_CTRLMODE_3_SAMPLES;
		/* Kernel ~7.0: can_priv.clock_freq became can.clock.freq
 * (grouped struct can_clock). */
		priv->can.clock.freq = 8000000;
		SET_NETDEV_DEV(ndev, &intf->dev);
	}

	/* Exactly one worker for both netdevs; CH0 remains allocated as
 * transport context until after kthread_stop(). */
	usb->worker = kthread_run(xlcan_worker, usb->channels[0],
				   "xlcan-worker");
	if (IS_ERR(usb->worker)) {
		ret = PTR_ERR(usb->worker);
		usb->worker = NULL;
		goto err_usb;
	}

	for (i = 0; i < usb->num_channels; i++) {
		ndev = usb->channels[i]->netdev;
		ret = register_candev(ndev);
		if (ret) {
			dev_err(&intf->dev, "register_candev ch%u: %d\n", i, ret);
			goto err_usb;
		}
		/* Option B: no driver-side echo SKB. CAN core local
 * loopback remains standard; an FW RX echo is added only with HW
 * loopback ON. */
		ndev->flags &= ~IFF_ECHO;
		registered++;
		netdev_info(ndev, "CANcase XL netdev ch%u (FW-Ident: %s)\n",
			    i, ident);
	}
	return 0;

err_usb:
	xlcan_worker_stop(usb);
	for (i = 0; i < registered; i++)
		unregister_candev(usb->channels[i]->netdev);
	xlcan_rx_urb_free(usb);
	for (i = 0; i < 2; i++) {
		if (usb->channels[i]) {
			skb_queue_purge(&usb->channels[i]->txq);
			free_candev(usb->channels[i]->netdev);
			usb->channels[i] = NULL;
		}
	}
	usb_set_intfdata(intf, NULL);
	kfree(usb);
	return ret;
}

static void xlcan_disconnect(struct usb_interface *intf)
{
	struct xlcan_usb *usb = usb_get_intfdata(intf);
	unsigned int i;

	if (!usb)
		return;
	/* Immediately abort active RX URBs so that a waiting worker
 * does not wait on a completion until the timeout. */
	xlcan_rx_urb_kill(usb);
	/* First lock new ops/TX and stop the only producer of TX/RX/
 * error frames, only then unregister the netdevs. The
 * worker pointer has already been nulled under worker_lock. */
	xlcan_worker_stop(usb);
	for (i = 0; i < usb->num_channels; i++) {
		if (usb->channels[i])
			unregister_candev(usb->channels[i]->netdev);
	}
	/* The worker is now the last possible submit producer. The
 * repeated kill in the free path closes a submit race during
 * the stop; only then may URBs and the USB structure be freed
 * (no completion after free = UAF). */
	xlcan_rx_urb_free(usb);
	for (i = 0; i < usb->num_channels; i++) {
		if (usb->channels[i]) {
			skb_queue_purge(&usb->channels[i]->txq);
			free_candev(usb->channels[i]->netdev);
			usb->channels[i] = NULL;
		}
	}
	usb_set_intfdata(intf, NULL);
	kfree(usb);
}

static const struct usb_device_id xlcan_usb_ids[] = {
	{ USB_DEVICE(XLCAN_VID, XLCAN_PID) },
	{ }					/* termination		*/
};
MODULE_DEVICE_TABLE(usb, xlcan_usb_ids);

static struct usb_driver xlcan_usb_driver = {
	.name			= KBUILD_MODNAME,
	.probe			= xlcan_probe,
	.disconnect		= xlcan_disconnect,
	.id_table		= xlcan_usb_ids,
};

module_usb_driver(xlcan_usb_driver);
