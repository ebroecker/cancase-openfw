// SPDX-License-Identifier: GPL-2.0
/*
 * xlcan.c - SocketCAN netdev-Treiber fuer den CANcase XL unter openfw.
 *
 * PROTOKOLLBASIS (bewiesen; Quellen: v0.2-Firmware op_dispatch.c +
 * usb_transport.c, Bridge cancase_slcan.py/cancase_usb.py, E2E-GRUEN):
 * Die Firmware spricht ein binäres Command/Reply-Protokoll ueber Bulk
 * (EP 0x01 OUT / 0x81 IN), NICHT ueber EP0-OUT-Data-Stages (GS-USB-
 * Achse: 6/7, Engine-Grenze, 6-Beine-Beweis 2026-12-21).
 *
 *   Kommando: { u16 op LE, u16 0, u32 plen LE, payload }
 *   Antwort : 16-B-Header { 0x90, u8 0, u8 status, u8 pad,
 *              u16 op LE, u16 pad, u32 addr LE, u32 len LE } + len B
 *              Nutzdaten, in <= 64-B-USB-Paketen (BC_SEND-Chunks mit
 *              Drain-Gate-Pacing ~0.3 ms).
 *
 *   op 0x33 Ident, 0x23 Binaer-TX (16-B-Payload), 0x21 RX-Poll
 *   (20-B-Records), 0x25 Konfig (9 B inkl. Kanal), 0x46 Diagnose
 *   (42 B inkl. Kanal-Anfrage). Protokoll-Minimum: FW >= 0.20.
 *   Ausnahme OP 0x21 ab v0.20: 9-B-Reply-Header {u16 0x00A1, u16 errcode,
 *   u32 request_id, u8 n} statt des allgemeinen 16-B-0x90-Headers.
 *
 * DESIGN-REGELN (Projekt-Akte):
 *   - KEIN set_configuration (wedged das Geraet; FW laeuft in Config 2,
 *     der Bootcode in Config 1 - beides ist GATE, nicht Einstellung).
 *   - KEIN op 0x66 / 0x10-0x66 (Soft-Reboot = WD-Reset = RAM-Image weg).
 *   - Bind NUR wenn aktive USB-Config == 2 UND op-0x33-Ident
 *     "openfw" enthaelt UND die Version >= 0.20 ist. Sonst -ENODEV
 *     (Bootcode gehoert dem fwloader; gleiche VID/PID fuer beide).
 *   - Bulk-Wedge ist der bekannte Fehlermodus: Transport-Resync mit
 *     Drain-Phase, niemals blind weiterschreiben. Heilung: Replug
 *     (Bootcode) + Reflash, oder Kaltstart.
 *
 * v0.1 (2026-12-21): ein KAN_CH0-Netdev, Poll-Betrieb ueber einen
 * Kthread, null Firmware-Aenderung.
 *
 * v0.2 (2026-12-22): Bus-Off-Recovery + State/Berr-Reporting (M2+M3).
 *   - Bus-Off-Delta fuehrt jetzt can_bus_off() aus: netdev geht auf
 *     BUS_OFF, TX-Queue stoppt, restart_ms/restart (Netlink) greifen.
 *   - op 0x22 Flags-Bit 1 = Bus-Off-Policy (FW >= v0.3): 0 = NOTIFY
 *     (Host entscheidet), 1 = AUTO (FW-Default). Treiber fordert NOTIFY
 *     an; alte FW ignoriert das Bit (bleibt AUTO).
 *   - do_get_berr_counter (SJA1000 TXERR/RXERR, FW >= v0.3 via 0x46
 *     Nutzdaten [26]/[27], Laengen-Gate) + Zaehler-basiertes
 *     do_get_state (96/127-Schwellen der CAN-Spec).
 *
 * v0.3 (M4): FW >= v0.4 liefert zusaetzlich ECC/ALC und Error-Zaehler
 * in 0x46[28..41]. Deltas werden als SocketCAN-Error-Frames gemeldet
 * (Bus_Error, Arbitration Lost, Overrun sowie Warning/Passive).
 *
 * v0.4 (M4b): FW >= v0.5 bietet LOOPBACK und 3_SAMPLES über op 0x22
 * Flags Bit 2/3 an. Loopback-Echos kommen dann über den FW-RX-Pfad;
 * der treiberseitige TX-Echo wird unterdrückt, der CAN-Core-Local-Loopback
 * bleibt davon unberührt. SAM wird über 500 kbit/s abgelehnt.
 *
 * v0.5 (M5): FW >= v0.6 bekommt kompakten Binaer-TX ueber op 0x23
 * (16 B Payload). Aeltere FW bleibt auf dem unbeaenderten ASCII-Pfad
 * op 0x20; Reply-Status, Pacing und Transport-Retry sind gemeinsam.
 *
 * v0.6 (M5-URB): nur der 0x21-RX-Round-Trip verwendet zwei preallocated
 * URBs und Completion-Waits. Alle anderen Ops bleiben synchron; die FW
 * sendet weiterhin ausschließlich Antworten auf Kommandos, kein Push.
 *
 * v0.7 (M5-CH1): zwei Netdevs an einer USB-Instanz, Kanalbyte in
 * 0x22/0x23/0x46 und kanalbezogene Diagnose (FW >= 0.7).
 *
 * v0.8 (M5-ltick): software RX-Timestamps aus dem gemeinsamen FW-ltick.
 *
 * v0.9 (M6): hartes Minimum FW >= 0.8; ASCII-op 0x20 und saemtliche
 * Kompatibilitaetszweige entfernt. Immer zwei Kanaele, Binaer-TX und
 * das feste 42-B-Diagnose-Layout.
 *
 * v0.10: Reply-Header fail-closed pruefen (beide Marker-Bytes, Op-Echo,
 * deklarierte und tatsaechliche Laenge) und unvollständige Antworten nicht
 * mehr als Erfolg werten. TX mit 25-ms-Mindestabstand je Kanal takten,
 * ohne unter cmd_lock zu schlafen; dadurch bleibt der RX-Pfad ungedrosselt.
 *
 * v0.13: Config-Op 0x22 -> 0x25, FW-Minimum v0.14. 0x22 ist reserviert
 * und darf nicht als Host-Kommando gesendet werden.
 *
 * v0.14: berr-Snapshotlogik und explizite Start/Stop-Kette mit Config-Op
 * 0x25 konsolidiert.
 *
 * v0.15: Nur der Reply-Read des Config-Ops 0x25 wartet 500 ms auf die
 * Antwort nach dem Re-Init; alle anderen Op-Timeouts bleiben unveraendert.
 *
 * v0.16: Option B — kein treiberseitiges TX-Echo. Der CAN-Core-Local-Loopback
 * bleibt SocketCAN-Standard; ein FW-RX-Echo kommt nur bei HW-Loopback ON hinzu
 * (ON=2x, OFF=1x). IFF_ECHO bleibt bewusst deaktiviert.
 *
 * v0.20: OP 0x21 ausschliesslich mit FW >= 0.20 als Peek+ACK. Neue 9-B-
 * Payload und eigener 9-B-Reply-Header mit request_id; bounded Retry bei
 * got=0, ACK erst nach vollstaendiger Record-Verarbeitung.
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

/* ---- USB / Protokoll-Konstanten (bewiesene Fakten) -------------------- */
#define XLCAN_VID			0x1248
#define XLCAN_PID			0x1001
#define XLCAN_EP_OUT			0x01
#define XLCAN_EP_IN			0x81
#define XLCAN_CFG_REQUIRED		2	/* FW laeuft in Config 2	*/
#define XLCAN_IFACE			0

#define XLCAN_IDENT_PREFIX		"openfw cancase-openfw"
#define XLCAN_IDENT_PREFIX_LEN		21

#define XLCAN_CMD_HDR			8	/* op u16, 0 u16, plen u32	*/
#define XLCAN_REPLY_HDR			16	/* 0x90-Marker-Header		*/
#define XLCAN_REPLY_MAGIC		0x90
#define XLCAN_CHUNK			64	/* BC_SEND-Chunk (FPGA-FIFO)	*/
#define XLCAN_REPLY_CAP			512	/* send_reply-Kapazitaet FW	*/
#define XLCAN_IO_TIMEOUT_MS		50	/* pro Einzel-Read/-Write	*/
#define XLCAN_CONFIG_REPLY_TMO_MS	500	/* nur 0x25: Reply nach Re-Init */
#define XLCAN_REPLY_BUDGET_MS		500	/* Budget je Kommando		*/
#define XLCAN_RESYNC_IDLE_MS		30	/* Drain: 2x Idle-Reads	*/
/* OP 0x21 antwortet seit v0.20 auch bei leerem Ring sofort mit n=0.
 * Der kurze Timeout gilt nur fuer einen tatsächlich ausbleibenden Reply;
 * got=0 wird mit frischer Request-ID bounded wiederholt. */
#define XLCAN_RX_POLL_TMO_MS		20
#define XLCAN_RX_RETRY_MAX		3
#define XLCAN_RX_RETRY_BACKOFF_MS	2
#define XLCAN_RX_TRAILING_TMO_MS	1
/* Idle-Backoff-Deckel (Fix v0.1m, D5-Rerun: 1 Frame im Burst-Start-
 * Uebergang, Backoff stand auf 50 ms). Der FW-Ring fasst nur 80 ms
 * Verkehr @200 fps; die Detektionslatenz im Leerlauf darf dem Backoff
 * nicht ausgeliefert werden. Deckel 10 ms: Zyklus = 10 ms Schlaf +
 * 20 ms Leer-Poll-Timeout, Worst-Case-Backlog ~6 Frames < 16 Slots. */
#define XLCAN_IDLE_WAKE_CAP_MS	10

/* Firmware-ops (op_dispatch.c) */
#define XLCAN_OP_IDENT			0x33
#define XLCAN_OP_RX_POLL		0x21
#define XLCAN_OP_CONFIG			0x25
#define XLCAN_OP_TX_BIN			0x23
#define XLCAN_OP_DIAG			0x46

#define XLCAN_CMD_PAYLOAD_MAX		16	/* groesster Op: 0x23 TX */
#define XLCAN_TX_BIN_LEN		16	/* op 0x23: feste Payload	*/
#define XLCAN_OP21_CMD_PAYLOAD_LEN	9	/* request_id, ack_id, max_records */
#define XLCAN_OP21_REPLY_HDR		9	/* op|0x80, errcode, request_id, n */
#define XLCAN_OP21_REPLY_MAGIC		0x00A1
#define XLCAN_REC_LEN			20	/* RX-Record (FW rxq)		*/
#define XLCAN_RXQ_SLOTS			16	/* FW-Ring, max_records max. 16	*/
#define XLCAN_DIAG_LEN			42	/* op-0x46-Nutzdaten ab FW 0.8 */
#define XLCAN_DIAG_TXERR		26
#define XLCAN_DIAG_RXERR		27
#define XLCAN_DIAG_LAST_ECC		28
#define XLCAN_DIAG_LAST_ALC		29
#define XLCAN_DIAG_BUS_ERROR_COUNT	30
#define XLCAN_DIAG_ARB_LOST_COUNT	34
#define XLCAN_DIAG_OVERRUN_COUNT	38

/* op 0x46-Nutzdaten-Layout (op_dispatch.c, buchstabil) */
#define XLCAN_DIAG_ERR			3	/* CAN_ERR_ACTIVE/PASSIVE/BUSOFF */
#define XLCAN_DIAG_TXCNT		4
#define XLCAN_DIAG_RXCNT		8
#define XLCAN_DIAG_BUSOFFCNT		12
#define XLCAN_DIAG_RING			16	/* [16]=h [17]=t [18]=used	*/
#define XLCAN_DIAG_LAST_TXRC		19
#define XLCAN_DIAG_FW_STATE		24	/* Lebenszyklus, unveraendertes Echo */

/* CAN-Zustand der FW: state=4 nachgewiesen bei gruen laufender E2E-
 * Kette. Der enum liegt in candriver.h (ausserhalb des Treibers);
 * hier nur informativ - die Zaehler sind die verlaessliche Basis. */
#define XLCAN_FW_STATE_OPERATIONAL	4

/* FW-Sentinel in op 0x46 last_tx_rc: -1000 = "noch kein TX gelaufen"
 * (Initialwert der FW), KEIN Fehler. */
#define XLCAN_FW_TXRC_NOTRUN		(-1000)

/* Worker-Timing */
#define XLCAN_POLL_FAST_MS		2	/* Verkehr/Queue nicht leer	*/
#define XLCAN_POLL_IDLE_MS		50	/* Ruhe: exponentiell bis hier	*/
#define XLCAN_DIAG_INTERVAL_MS		1000	/* 0x46-Statuszyklus		*/
#define XLCAN_TX_PER_CYCLE		16
#define XLCAN_TX_PACING_MS		25	/* FW-Completion + Reserve	*/
#define XLCAN_TXQ_MAX			64	/* softwareseitige TX-Queue	*/
/* Konservative Frame-Bitlaenge fuer TX-Pacing (klassisch, Worst Case
 * mit Stuffing-Schaetzung): ~130 Bits. */
#define XLCAN_TX_FRAME_BITS		130

/* Software-RX-Zeitstempel aus dem FW-ltick (~1330 Hz, kein HW-Clock).
 * Die EMA und das Plausibilitaetsband begrenzen Ausreisser; 100 ms
 * Mindestabstand verhindert Raten-Updates innerhalb eines Bursts. */
#define XLCAN_LTICK_DEFAULT_HZ		1330
#define XLCAN_LTICK_NS_MIN		625000
#define XLCAN_LTICK_NS_MAX		1250000
#define XLCAN_LTICK_RATE_MIN_NS		(100 * NSEC_PER_MSEC)
#define XLCAN_LTICK_EMA_SHIFT		3	/* neu = 7/8 alt + 1/8 Sample */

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

/* Eine USB-Instanz fuer beide Kanaele: ein Bulk-Endpunktsatz, ein Lock,
 * ein Worker und genau zwei preallocated RX-URBs. */
struct xlcan_usb {
	struct usb_device	*udev;
	struct usb_interface	*intf;
	struct mutex		cmd_lock;
	/* Schuetzt worker/disconnecting gegen Netdev-Ops und Disconnect. */
	struct mutex		worker_lock;
	bool			disconnecting;

	/* DMA-sichere Transferpuffer: usb_bulk_msg verbietet Stack-Puffer
	 * (Kernel 7.0: "transfer buffer is on stack" WARN + -EAGAIN). Die
	 * usb-Struktur liegt im Heap (kzalloc), alle Nutzungen laufen unter
	 * cmd_lock. */
	u8			cmd_buf[XLCAN_CMD_HDR + XLCAN_CMD_PAYLOAD_MAX];
	u8			reply_buf[XLCAN_REPLY_CAP];
	u8			drain_buf[XLCAN_REPLY_CAP]; /* kein 64-B-EOVERFLOW */
	struct task_struct	*worker;

	/* Nur 0x21: zwei wiederverwendbare URBs. Die Puffer bleiben in
	 * dieser Heap-Struktur; der Callback schreibt nur Status und
	 * complete(), niemals skb/netif_rx/Logging. */
	struct urb		*rx_cmd_urb;
	struct urb		*rx_reply_urb;
	struct completion	rx_done;
	int			rx_urb_error;
	u32			rx_urb_submitted;
	u32			rx_urb_timeouts;
	u32			rx_foreign_ch;

	/* OP-0x21-Peek+ACK, ausschliesslich unter cmd_lock. Jede OUT-
	 * Submission bekommt eine frische ID (0 ist reserviert). Last
	 * complete wird erst nach vollstaendiger Record-Verarbeitung
	 * gesetzt und vom naechsten OUT als ack_request_id verwendet. */
	u32			rx_next_request_id;
	u32			rx_outstanding_id;
	u32			rx_last_complete_id;
	u32			rx_retry_count;
	bool			rx_outstanding;
	bool			rx_last_complete_valid;

	/* Replikat des EINEN un-ACKten FW-Stage. Nach einem teilweisen
	 * Delivery-Fehler werden identische Records anhand aller 20 B
	 * dedupliziert; erst wenn jeder Record zugestellt wurde, darf der
	 * naechste OUT ACKt. */
	u8			rx_retry_records[XLCAN_RXQ_SLOTS][XLCAN_REC_LEN];
	u8			rx_retry_delivered[XLCAN_RXQ_SLOTS];
	u8			rx_retry_n;
	bool			rx_retry_valid;

	/* EIN FW-ltick fuer beide Kanaele. Alle Felder werden nur vom
	 * RX-Worker unter cmd_lock verwendet; t_ref_ns ist CLOCK_REALTIME. */
	u32			ltick_ref;
	ktime_t			t_ref_ns;
	u32			tick_ns_est;
	u64			ltick_resyncs;
	bool			ltick_valid;

	/* Transport-Resync (m-Wedge-Gedaechtnis: erst drainen, dann neu) */
	bool			need_drain;

	struct xlcan_priv	*channels[2];
	unsigned int		num_channels;
};

/* Pro Netdev nur kanalbezogener Zustand. can MUSS first bleiben, damit
 * netdev_priv() weiterhin auf xlcan_priv zeigt. */
struct xlcan_priv {
	struct can_priv		can;		/* MUSS first: netdev_priv	*/
	struct xlcan_usb	*usb;
	struct net_device	*netdev;
	u8			ch;
	struct sk_buff_head	txq;

	/* FW-Zaehler-Spiegel (Delta-basiert, siehe xlcan_diag_apply) */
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
	bool			channel_up;	/* op 0x25 gelaufen		*/
	unsigned long		next_tx;	/* fruehester naechster 0x23	*/

	/* Letzter Live-Snapshot des 1-s-Diag-Pollers, nur zur Anzeige.
	 * Kein Abnahmekriterium darf sich ohne Alterspruefung auf diesen
	 * Cache stuetzen. Kein on-demand-0x46-Sync in den Gettern: Deren
	 * Kontext kann atomar sein (Restart-Worker/Netzwerkpfade), URB-Sync
	 * und Sleep sind dort unzulaessig. diag_seq schuetzt zusammen gehoerige
	 * Felder vor gemischten Alt/Neu-Lesern. */
	enum can_state		diag_state;
	bool			diag_valid;
	seqcount_t		diag_seq;
};


/* ---- Protokoll-Primitiven ---------------------------------------------- */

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

/* Reply-Header fuer synchrone und asynchrone Transfers gleich pruefen.
 * 1 = vollstaendig, 0 = noch unvollstaendig, -EPROTO = Desync. Bei jedem
 * Header-/Laengenverstoss wird der Endpoint vor dem naechsten Kommando
 * gedraent; niemals fremde oder unvollstaendige Bytes als Antwort werten. */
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

/* Op-spezifische Laengen sind ebenso verbindlich wie der generische Header. */
static int xlcan_reply_format_error(struct xlcan_priv *priv, u16 op, int len)
{
	dev_err_ratelimited(&priv->usb->intf->dev,
		"Ungueltiges 0x%04X-Antwortlayout (%d B), Resync\n", op, len);
	priv->usb->need_drain = true;
	return -EPROTO;
}

/* Antwort einlesen. WICHTIG (Fix v0.1l, bewiesen 2026-12-22): Der Read
 * fordert IMMER das volle Rest-Budget an, NICHT nur 64 B. Grund: die
 * FW sendet die Antwort in <= 64-B-Paketen; eine Antwort mit >= 10
 * Records (217 B) hat als ersten Chunk ein EXAKT 64 B grosses Paket.
 * Bei einem auf 64 B begrenzten Read fuellt das Paket das Buffer exakt
 * OHNE Short-Packet-Ende -> USB-Stack meldet -EOVERFLOW (-75) und der
 * komplette Drain schlaegt fehl (D5: geliefert=0 @200 fps, moderat
 * mit <= 57 B-Antworten lief es). Bulk-IN mit grossem Buffer liefert
 * mehrere Pakete auf einmal und terminiert sauber am Short-Packet
 * am Ende der Antwort. Rueckgabe: Gesamtlaenge oder -errno. */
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
			/* Auch bei Timeout bereits gelieferte Bytes zaehlen. */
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
		/* Auch ein ankommender Header ohne vollstaendige Nutzdaten ist
		 * ein Desync. Der gemeinsame Puffer darf nicht mit alten Bytes
		 * aus einem frueheren Op als vollstaendige Antwort erscheinen. */
		dev_err_ratelimited(&priv->usb->intf->dev,
			"Unvollstaendige Antwort auf 0x%04X (%d B), Resync\n",
			op, got);
		priv->usb->need_drain = true;
		return -EPROTO;
	}
	return -ETIMEDOUT;
}

/* Drain-Phase nach Desync: lesen, bis der Stream 2x idle war
 * (bewaehrte Praxis: EP leeren, bevor neue Kommandos gehen). Nur ein
 * tatsaechlich sauber abgelaufener Drain loescht need_drain. */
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
			/* EPIPE ist kein Idle-Read; nach clear_halt und etwaigen
			 * Daten werden wieder zwei echte Idle-Reads verlangt. */
			idle = 0;
		} else if (ret < 0 && ret != -ETIMEDOUT) {
			/* Need_drain bleibt gesetzt: kein Kommando auf einen
			 * nachweislich noch unsauberen Endpoint schreiben. */
			return ret;
		} else if (actual > 0) {
			/* Auch Daten kurz vor einem Timeout sind kein Idle. */
			idle = 0;
		} else {
			idle++;
		}
	}
	priv->usb->need_drain = false;
	return 0;
}

/* Ein vollstaendiger Transfer: Kommando senden, Antwort lesen.
 * Aufrufer haelt cmd_lock. Rueckgabe: Antwortlaenge (>= 16) oder -errno. */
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
		/* Auch ein OUT-Fehler kann nach einem teilweise gesendeten
		 * Kommando eine IN-Antwort hinterlassen. */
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

/* ---- Asynchroner 0x21-Round-Trip ---------------------------------------
 * Die FW hat keinen Push-Endpunkt: OUT und IN bleiben ein cmd->reply-
 * Paar. Nur das Warten wird durch preallocated URBs ersetzt. Der Aufrufer
 * haelt cmd_lock; dadurch kann kein synchroner Op denselben Puffer
 * waehrend eines aktiven RX-URBs benutzen. */
static void xlcan_rx_urb_complete(struct urb *urb)
{
	struct xlcan_priv *priv = urb->context;

	/* Atomic context: absichtlich nur Fehler-Merker und Completion. */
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
		/* Status VOR dem Kill sichern. usb_kill_urb() erzeugt beim
		 * Selbst-Unlink typischerweise -ENOENT; das ist hier kein
		 * Geraetefehler. Andere vor/nach dem Kill gemeldete Fehler
		 * bleiben dagegen verbindlich. */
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
		/* Nur wait_for_completion_timeout() darf als retryfaehiger
		 * Leer-Timeout gelten, niemals ein URB-eigener Timeout-Status. */
		return ret == -ETIMEDOUT ? -EIO : ret;
	}
	*actual = urb->actual_length;
	return 0;
}

static u32 xlcan_rx_alloc_request_id(struct xlcan_usb *usb)
{
	u32 id = usb->rx_next_request_id + 1;

	/* request_id=0 ist fuer den Host reserviert/ungueltig; beim Wrap
	 * wird sie uebersprungen. ack_request_id=0 bedeutet weiterhin
	 * ausdruecklich "kein ACK". */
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

/* OP21-eigener Parser: 9-B-Header, Request-ID und exakte Record-Laenge.
 * 1 = vollstaendig, 0 = weitere Bytes noetig, -EPROTO = Desync.
 * Eine fremde/spaete Request-ID wird niemals als eigene Antwort
 * akzeptiert und loest kein Delivery und kein ACK-Update aus. */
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

/* Ein exakt passender Short-Read kann bereits gueltig wirken, obwohl
 * trailing Bytes erst im naechsten URB liegen. Vor Delivery/ACK genau ein
 * kurzer Leseversuch: Timeout ohne Bytes = sauber, jede andere Zahl/Fehler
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
		return complete; /* zero-length URB, keine trailing Bytes */
	ret = xlcan_rx_reply_check(priv, request_id, buf, got,
				   XLCAN_REPLY_CAP);
	if (ret >= 0) {
		usb->need_drain = true;
		return -EPROTO;
	}
	return ret;
}

/* Wie xlcan_reply_recv(), aber mit dem einen preallocated IN-URB und dem
 * OP21-Parser. Das 500-ms-Gesamtbudget und 20-ms-Einzel-Timeout bleiben
 * fuer einen Versuch erhalten; Retries werden von xlcan_rx_xfer() bounded. */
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
		/* Auch Fehler-/Timeout-URBs koennen bereits Bytes geliefert
		 * haben. Niemals daraus einen sauberen got=0-Retry machen. */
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

	/* Keine Bytes = normaler Timeout. Jede begonnene, aber nicht
	 * vollstaendig empfangene Antwort ist dagegen ein Desync. */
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

	/* Genau ein ausstehender OP21. Bei got=0 wird mit kurzer Pause und
	 * frischer request_id wiederholt; ack_request_id bleibt dabei der
	 * letzte vollstaendig empfangene+verarbeitete Reply. Peek macht den
	 * Retry idempotent. Spaete/fremde IDs sieht der Parser als Desync. */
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

		/* Kein Reply nach dem bounded Retry: der Stage ist weiterhin
		 * un-ACKt und damit unbedenklich. Vor jedem anderen Op bzw.
		 * naechsten Poll quarantine/drainen, damit ein Spaetreply nie
		 * blind zugeordnet wird. */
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
	/* Erst beide URBs synchron killen, erst danach URB-Objekte und
	 * schließlich die usb-Struktur freigeben (Completion-UAF-Schutz). */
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

/* v0.1q: async Config-Wechsel aus der Probe heraus braucht den
 * usb_driver vor der Definition (Definition siehe unten). */
static struct usb_driver xlcan_usb_driver;

/* Klassifiziere, wer auf dem Interface antwortet: 1 = Bootcode
 * ("bootcode:" ab Reply[4], Reply beginnt {0xB3,0x00} = op|0x80),
 * 0 = Runtime-FW (0x90-Header), <0 = keine Antwort/Fehler.
 * Raw-Query wie fwloader: 4 B {0x33,0,0,0}. */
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

/* ---- Bootcode-FW-Loader (Config 1) -------------------------------------- *
 *
 * Laeuft der Bootcode (Config 1), laedt der Treiber unsere openfw selbst
 * per request_firmware() in den SRAM und startet sie - wie cancasexl-
 * linux es fuer die OEM-FW macht, nur mit unserem lizenzfreien Image.
 * Bewiesene Bootcode-Fakten (fwloader.py 2026-12-22, pcap-Analyse):
 *  - Bootcode: Config 1, Bulk EP 0x01 OUT / 0x81 IN (wie die FW).
 *  - op 0x33 (u16 op, u16 0): Bootcode antwortet String mit
 *    "bootcode:" ab Reply-Offset 4 (natuerliches Boot-Gate).
 *  - op 0x41: 60-B-Nullpayload, 60-B-Reply (Handshake).
 *  - op 0x40: {u16 0x40, u16 final, u16 0, u32 ram_addr, u32 len,
 *    data..., 0x00}. len IMMER auf volle 1265 B padden (der Bootcode
 *    kennt keine kleineren 0x40-Kommandos; Padding landet in freiem
 *    RAM hinter dem Image). Non-final: 6-B-ACK {0xC0,0x00, 0,0, ...}.
 *    FINAL: KEIN ACK - der Bootcode startet das Image sofort, die USB-
 *    Seite wird uebergeben (Reply-Verlust = Erfolg!).
 *  - Reply kann pro Richtung EIN Paket nach Toggle-Paritaets-Mismatch
 *    verloren gehen: Kommando einfach erneut senden (bootcode schreibt
 *    dieselben Daten an dieselbe Adresse = idempotent), vorher drainen.
 *  - Passwort/Flash-Kette (0x15/0x11/0x12/0x13) wird NICHT benutzt:
 *    RAM-Pfad 0x40 ist passwortfrei und Null-Flash-Risiko.
 * Nach dem Start re-enumeriert das Geraet als Config 2; wir binden das
 * Config-1-Interface NICHT und werden am neuen Device erneut geprobed.
 */
#define XLCAN_FW_FILE		"cancase-openfw.bin"
#define XLCAN_BOOT_RAM_BASE	0x15000
#define XLCAN_BOOT_CHUNK	1265
#define XLCAN_BOOT_HDR		14	/* 2+2+2+4+4, dann data		*/
#define XLCAN_BOOT_TMO_MS	2000	/* pro Einzel-Read/-Write	*/
#define XLCAN_BOOT_RETRIES	4	/* Toggle-Drop-Resend		*/
/* SRAM-Fenster des Bootcodes: [0x15000, 0x40000) */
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

/* Ein Bootcode-Kommando mit Reply-Erwartung. Reply-Verlust (Toggle-
 * Drop) => drainen und Kommando erneut senden (idempotent bewiesen). */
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

/* Bootcode-Modus verifizieren (op 0x33, "bootcode:" ab Offset 4).
 * WICHTIG (v0.1o): Kommandopuffer liegt IM Heap (cmd), NIE auf dem
 * Stack - usb_bulk_msg mit Stack-Puffer ist bewiesen kaputt (Kernel
 * 7.0: "transfer buffer is on stack" WARN + -EAGAIN/-11, zuerst bei
 * 155 s gesehen; WARN_ONCE versteckt spaetere Vorkommen). */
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
		return -ENOENT;	/* nicht der Bootcode			*/
	return 0;
}

/* Kompletter RAM-Download + Start. Rueckgabe 0 = Image gestartet. */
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

	/* DMA-sichere Puffer (KEINE Stack-Puffer, Kernel-7.0-Regel) */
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
	/* 0x33-Reply-Reste entfernen (falls laenger als ein Paket),
	 * dann op 0x41 Handshake (60 B Nullpayload, 60 B Reply).
	 * Kommando liegt im HEAP-Puffer cmd (v0.1o, Stack-Regel). */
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
		/* auf volle Chunk-Laenge padden (bewiesene Bootcode-Regel) */
		memset(&cmd[XLCAN_BOOT_HDR + dlen], 0,
		       XLCAN_BOOT_CHUNK - dlen);
		cmd[XLCAN_BOOT_HDR + XLCAN_BOOT_CHUNK] = 0x00;

		if (final) {
			/* FINAL-SEMANTIK (fwloader-Beweis 2026-12-13 +
			 * Replug-Test v0.1o 2026-12-22): Der Bootcode
			 * startet das Image ENTWEDER selbst beim Final-
			 * Chunk (kein ACK, USB wird uebergeben) ODER er
			 * ACKt und erwartet das Vendor-Start-Kommando
			 * (ctrl: bmRequestType 0x40, bRequest 1,
			 * wValue 1) - fwloader sendet es IMMER, nach
			 * Auto-Start laeuft es harmlos ins Leere.
			 * v0.1n/o liessen das ACK liegen und sendeten
			 * das Start-Kommando nie => Geraet blieb im
			 * Bootcode (keine Re-Enumerierung, bewiesen). */
			int actual, wret, rret, ractual = 0;
			bool acked = false;

			/* Write-Fehler ist ein echter Fehler (Reply-
			 * Verlust dagegen = Erfolg); nur das ACK
			 * darf fehlen. */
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
			/* ACK-Versuch (500 ms, wie fwloader): ACK
			 * {0xC0,0x00,0,0} = Bootcode hat NICHT
			 * selbst gestartet. */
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
			/* Vendor-Start-Kommando IMMER senden
			 * (fwloader-Semantik); Fehler nach Auto-
			 * Start (USB gone) ist normal und harmlos. */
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
		/* Non-final: 6-B-ACK {0xC0,0x00, errcode 0} */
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

/* ---- Firmware-Ops ------------------------------------------------------ */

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
	/* Fail-closed: nur eine vollstaendig empfangene, nicht-leere Ident,
	 * die genau in den Empfangs- und Zielpuffer passt. */
	if (payload_len == 0 || payload_len >= (u32)cap ||
	    payload_len != (u32)(len - XLCAN_REPLY_HDR))
		return xlcan_reply_format_error(priv, XLCAN_OP_IDENT, len);
	n = (int)payload_len;
	memcpy(str, &reply[XLCAN_REPLY_HDR], n);
	str[n] = '\0';
	return 0;
}

/* Vollstaendiges Versions-Token nach dem bereits geprueften Prefix:
 * " v<digits>.<digits>" und optional exakt "-selftest". Verhindert,
 * dass sscanf Vorzeichen, Whitespace oder angehängten Muell akzeptiert. */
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

/* op 0x25: Bitrate + Listen-Only + Bus-Off-Policy + Ctrlmode + Kanal.
 * FW >= 0.14: immer 9 B, das neunte Payload-Byte (cmd[16]) ist priv->ch.
 * Flags: Bit 0 = listen-only, Bit 1 = 0 (NOTIFY), Bit 2 = loopback,
 * Bit 3 = triple-sampling. Der Re-Init betrifft nur priv->ch. */
static int xlcan_fw_config(struct xlcan_priv *priv, u32 bitrate)
{
	u8 payload[9] = { 0 };
	u8 *reply = priv->usb->reply_buf;
	u32 flags = (priv->can.ctrlmode & CAN_CTRLMODE_LISTENONLY) ? 1u : 0u;
	/* Bit 1 bleibt NOTIFY = 0, fuer beide Kanaele. */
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
	/* 0x25-Antwort kommt erst nach can_init_channel (Teardown-Busy-Wait
	 * 50 ms + sja_full_init + Engine-Dances ~60 ms). Das 50-ms-Budget
	 * produziert garantiert -110; die verspaetete Reply kollidiert danach
	 * mit dem 0x21-Poll (Op-Mismatch 0x25 statt 0x21) -> Desync-Kaskade.
	 * Bewiesen im Abnahme-Lauf 2026-12-26. Nur dieser Op bekommt 500 ms;
	 * 0x21/0x23/0x46 behalten ihre bisherigen Timeouts. */
	len = xlcan_xfer_tmo(priv, XLCAN_OP_CONFIG, payload, 9,
			     reply, XLCAN_REPLY_CAP,
			     XLCAN_CONFIG_REPLY_TMO_MS);
	if (len < 0)
		return len;
	if (len != XLCAN_REPLY_HDR + 1 ||
	    get_unaligned_le32(&reply[12]) != 1)
		return xlcan_reply_format_error(priv, XLCAN_OP_CONFIG, len);
	/* Header-Status (0x03 = reject) und Init-Ergebnis im Payload-
	 * Byte pruefen (op_dispatch.c op 0x25: r[16] = init rc,
	 * 0 = ok, 1 = can_init_channel fehlgeschlagen). */
	if (reply[2] != 0)
		return -EIO;
	if (reply[XLCAN_REPLY_HDR] != 0)
		return -EIO;
	/* Der erste TX nach jeder erfolgreichen 0x25-Konfiguration darf
	 * sofort laufen; das Pacing-Gate startet erst nach diesem TX. */
	priv->next_tx = 0;
	return 0;
}

static int xlcan_fw_tx(struct xlcan_priv *priv, const struct can_frame *cf)
{
	u8 bin[XLCAN_TX_BIN_LEN];
	u8 *reply = priv->usb->reply_buf;
	canid_t id;
	int ret, len;

	/* Reine CAN-ID ohne EFF/RTR-Flags; die Flags stehen in eigenen
	 * Bytes. data wird immer mit CAN_MAX_DLEN gepuffert, dlc begrenzt
	 * die gueltigen Bytes in der FW. FW >= 0.8 kennt nur diesen TX-Pfad. */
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
	/* Header-Status vor dem Payload auswerten: eine Error-Reply darf
	 * niemals als parse-OK Submission gelten. Ein etwaiges FW-Echo kommt
	 * ueber den normalen FW-RX-Pfad; der Kernel-Local-Loopback ist davon
	 * unabhaengig. */
	if (reply[2] != 0)
		return -EIO;
	/* FW-Status steht im PAYLOAD (reply[16], op_dispatch.c op 0x23):
	 * 0 = geparst (CAN-Senden erfolgt NACH der Reply, deferred, Ergebnis
	 * nur in 0x46 last_tx_rc), 2 = reject. */
	ret = reply[XLCAN_REPLY_HDR];
	if (ret == 0)
		return 0;
	if (ret == 2)
		return -EPROTO;
	return -EIO;
}

/* ltick ist ein modulo-2^32-Zaehler mit etwa 1330 Hz. host_now wird
 * einmal je 0x21-Reply in CLOCK_REALTIME genommen. Die Korrelation nimmt
 * an, dass Records und Reply nur etwa einen Poll-Abstand auseinanderliegen;
 * der Re-Anchor je Reply begrenzt die Drift auf genau diesen Abstand.
 * Vorzeichenbehaftete Differenzen erhalten die Burst-Reihenfolge und den
 * u32-Wrap (sofern der Abstand unter dem halben Zaehlerbereich bleibt). */
static ktime_t xc_ltick_to_ktime(struct xlcan_usb *usb, u32 ltick,
				 ktime_t host_now)
{
	s32 delta;

	/* Vor der ersten Referenz ist nur die Host-Ankunftszeit belastbar. */
	if (!usb->ltick_valid)
		return host_now;
	delta = (s32)(ltick - usb->ltick_ref);
	return ktime_add_ns(usb->t_ref_ns,
			    (s64)delta * (s64)usb->tick_ns_est);
}

/* Genau ein Aufruf je nicht-leerer Reply. Die Rate wird nur aus zwei
 * Reply-Ankern mit mehr als 100 ms Abstand geschaetzt. Ein Burst mit
 * identischem host_now kann die Rate daher weder gegen 0 treiben noch
 * sie ausreissen. Der Clamp und die 1/8-EMA glaetten zusaetzlich
 * Ausreisser. */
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

/* op 0x21: bis zu 16 Records (je 20 B) peeked und als SKB einliefern.
 * Rueckgabe: Record-Zahl n aus dem Wire-Reply oder -errno. ACK erst, wenn
 * jeder Record des identischen Stage zugestellt oder bereits dedupliziert
 * wurde. Das Replikat verhindert Verlust und Duplikate nach NET_RX_DROP. */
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

	/* Eine Re-Emission muss byte-identisch zum offenen Replikat sein.
	 * Kanal-/DLC-Fehler werden vor jeder Allocation oder Delivery ROT. */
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

	/* Neuen Stage als Replikat sichern, bevor irgendein Fehler nach
	 * teilweiser Delivery den ACK verhindert. */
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

	/* Nur noch nicht zugestellte Records allozieren und fuellen. */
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
		/* netif_rx nimmt das SKB in beiden Faellen; nur noch nicht
		 * zugestellte Eintraege duerfen unten freed werden. */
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

	/* Alle Records sind jetzt entweder neu zugestellt oder nachweislich
	 * bereits dedupliziert. Erst jetzt wird der naechste OUT ACKt. */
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

/* ECC.4 = 1 bedeutet RX, 0 bedeutet TX. Die Linux-UAPI kennt kein
 * CAN_ERR_PROT_DIR: CAN_ERR_PROT_TX ist die standardkonforme TX-Markierung.
 * CRC/ACK/Intermission werden ueber ihre LOC-Werte abgebildet. */
static void xlcan_emit_bus_error(struct xlcan_priv *priv, u8 ecc)
{
	canid_t error_class = CAN_ERR_BUSERROR | CAN_ERR_PROT;
	u8 type = CAN_ERR_PROT_UNSPEC;
	u8 location = ecc & 0x0F;       /* ECC.3..0: Bitposition */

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

/* FW >= 0.8 kennt genau ein Diagnoseformat: Status 0, deklarierte
 * 42 B Nutzdaten und tatsaechlich 58 B gesamt empfangen. */
static bool xlcan_diag_reply_valid(const u8 *reply, int len)
{
	return len == XLCAN_REPLY_HDR + XLCAN_DIAG_LEN &&
	       get_unaligned_le32(&reply[12]) == XLCAN_DIAG_LEN &&
	       reply[2] == 0;
}

/* Snapshot ungueltig machen, ohne mit dem Getter-Leser zu verschmelzen. */
static void xlcan_diag_invalidate(struct xlcan_priv *priv)
{
	write_seqcount_begin(&priv->diag_seq);
	WRITE_ONCE(priv->diag_valid, false);
	write_seqcount_end(&priv->diag_seq);
}

/* Error-Zaehler und berr-Uebergange: die erste gueltige 42-B-Antwort
 * definiert nur die Baseline und erzeugt keine historischen Error-Frames. */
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
			/* UAPI: CAN_ERR_LOSTARB Bitposition in data[0]. */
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
	/* Erst nach State und beiden Zahlern ist der Snapshot komplett. */
	WRITE_ONCE(priv->diag_valid, true);
	write_seqcount_end(&priv->diag_seq);
}

/* op 0x46 anwenden: Ring-Ueberlauf (FW-rx-Zaehlerdelta vs. gelieferte
 * Frames), Bus-Off-Ereignisse, last_tx_rc-Fehlerzaehlung. */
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

	/* M4 Error-Frames; der folgende M2-Bus-Off-Pfad bleibt unveraendert. */
	xlcan_diag_apply_errors(priv, reply);

	if (!priv->fw_seen) {
		priv->fw_tx = tx;
		priv->fw_rx = rx;
		priv->fw_busoff = busoff;
		priv->fw_seen = true;
		/* Frames vor dieser Baseline gehoeren nicht zum naechsten
		 * Delta-Intervall und duerfen nicht mitgezaehlt werden. */
		priv->delivered_since_diag = 0;
		return;
	}
	rx_delta = (s32)(rx - priv->fw_rx);
	bo_delta = (s32)(busoff - priv->fw_busoff);
	priv->fw_tx = tx;
	priv->fw_rx = rx;
	priv->fw_busoff = busoff;

	/* Ring-Ueberlauf: Die FW hat mehr Frames empfangen, als wir seit
	 * der letzten Diagnose geliefert haben (ihr Ring ueberschreibt
	 * die aeltesten). Differenz = verlorene Frames. */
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
	/* Traffic-Sichtbarkeit: eine Zeile je Diagnosezyklus mit Traffic */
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
		/* v0.2: Netdev in den BUS_OFF-Zustand ueberfuehren (Kern
		 * stoppt die TX-Queue; mit gesetztem restart_ms plant der
		 * Kern den Auto-Restart, sonst erfolgt er per
		 * "ip link set can0 type can restart"). do_set_mode(CAN_
		 * MODE_START) macht den bewaehrten vollen 0x25-Re-Init.
		 * Mit FW >= v0.3 (NOTIFY-Policy) heilt die FW NICHT mehr
		 * selbst, der Host ist der einzige Treiber des Recoverys;
		 * alte FW heilt vorher (State-Meldung dann konservativ). */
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
	/* last_tx_rc: -1000 ist der FW-Sentinel "noch kein TX" (kein
	 * Fehler). Echte negative Ergebnisse je Wert nur EINMAL zaehlen
	 * (nicht jede Sekunde aufs Neue). */
	if (last_txrc < 0 && last_txrc != XLCAN_FW_TXRC_NOTRUN &&
	    last_txrc != priv->fw_last_txrc) {
		priv->netdev->stats.tx_errors++;
		dev_warn_ratelimited(&priv->usb->intf->dev,
			"FW meldet Sende-Fehler last_tx_rc=%d\n",
			last_txrc);
	}
	priv->fw_last_txrc = last_txrc;
}

/* ---- Worker-Kthread ----------------------------------------------------- */

/* Busy-Sleep nach einem TX anhand einer klassischen Framezeit (~130 Bits).
 * Das eigentliche FW-Kapazitaets-Gate ist das unabhaengige 25-ms-next_tx;
 * dieser kurze Sleep bremst den anschließenden RX-Poll nicht aus. */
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

		/* Beide TX-Queues werden pro Zyklus bedient. Die Kanaele
		 * teilen sich diesen Worker und seine Poll-Zyklen; es gibt
		 * weiterhin nur eine USB-Serialisierung. Ein Transportfehler
		 * pausiert nur den betroffenen Kanal, nicht den anderen. */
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

				/* 0x46 enthaelt kein SR.TBS; daher die Alternative
				 * Minimum-Pacing. Vor Ablauf bleibt das Frame in der
				 * Queue. Kein msleep unter cmd_lock: RX und der andere
				 * Kanal werden in den folgenden Zyklen weiterbedient. */
				if (time_before(jiffies, priv->next_tx))
					break;
				skb = skb_dequeue(&priv->txq);
				if (!skb)
					break;
				cf = (struct can_frame *)skb->data;
				tries = (unsigned char *)skb->cb;
				ret = xlcan_fw_tx(priv, cf);
				if (ret == 0) {
					/* tx_packets zaehlt verifiziert geparste Submissions,
					 * nicht den realen Sendeerfolg. Dieser bleibt ueber
					 * 0x46 last_tx_rc und xlcan_diag_apply() sichtbar. */
					ndev->stats.tx_packets++;
					ndev->stats.tx_bytes += cf->can_dlc;
					priv->next_tx = jiffies +
						msecs_to_jiffies(XLCAN_TX_PACING_MS);
					/* Treiber macht KEIN lokales Echo. Eigenes TX erscheint im eigenen Socket
					 * ueber den CAN-Core-Local-Loopback (SocketCAN-Standard, immer aktiv).
					 * Zusaetzlich liefert die FW bei aktivem HW-Loopback (0x25 Bit 2) das
					 * Frame als RX-Record zurueck — candump zeigt dann 2x. Korrektes
					 * SocketCAN-Verhalten (Kernel-Echo + HW-Echo), bewiesen 2026-12-26:
					 * Probe ON=1x, Probe OFF=0x, Treiber ON=2x, Treiber OFF=1x. */
					dev_kfree_skb(skb);
					tx++;
					tx_gap = xlcan_tx_gap_ms(priv);
					/* Höchstens ein outstanding 0x23 je Kanal und
					 * Zyklus; die 25-ms-Sperre gilt ab dieser Reply. */
					break;
				} else if (ret == -EPROTO && !priv->usb->need_drain) {
					/* Nur Status 2 der FW ist ein Parse-Reject. -EPROTO
					 * mit need_drain ist ein Reply-Desync und läuft über
					 * die endliche Transport-Retry-Kette unten. */
					ndev->stats.tx_dropped++;
					dev_kfree_skb(skb);
				} else {
					/* Nach jedem Transportfehler zuerst Quarantaene:
					 * spaete Antworten koennen sonst den Retry mit
					 * gleichem Op-Echo als eigene Antwort bedienen.
					 * Auch Retries unterliegen dem 25-ms-Gate. */
					priv->usb->need_drain = true;
					priv->next_tx = jiffies +
						msecs_to_jiffies(XLCAN_TX_PACING_MS);
					/* Endliche Transport-Retry-Kette; der naechste
					 * Transfer drainiert vor dem erneuten Senden. */
					if (++(*tries) < 5)
						skb_queue_head(&priv->txq, skb);
					else {
						ndev->stats.tx_errors++;
						dev_kfree_skb(skb);
					}
					ndev->stats.tx_fifo_errors++;
					/* Nur diese Kanal-Schleife verlassen. */
					break;
				}
			}
		}

		/* Genau ein gemeinsamer RX-Strom pro Drain-Runde. Die Funktion
		 * verteilt die Records und erhöht delivered_since_diag jeweils
		 * am Ziel-Netdev, nicht am Transportkontext CH0. */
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

		/* Jeder aktive Kanal hat eigene Baselines und einen eigenen
		 * Diagzyklus; die USB-Anfrage selbst bleibt serialisiert. */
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
			/* Idle-Backoff und 10-ms-Deckel bleiben unveraendert. */
			if (idle_exp < idle_poll_ms)
				idle_exp = idle_exp ? idle_exp * 2 : 1;
			msleep_interruptible(min(idle_exp,
						 XLCAN_IDLE_WAKE_CAP_MS));
		}
	}
	return 0;
}

/* ---- Netdev-Operations -------------------------------------------------- */

static int xlcan_do_set_mode(struct net_device *ndev, enum can_mode mode);

static int xlcan_ndo_open(struct net_device *ndev)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	struct xlcan_usb *usb = priv->usb;
	int ret;

	/* open_candev() und die FW-Config bleiben in worker_lock: Disconnect
	 * kann weder den Worker stoppen noch usb/priv waehrend des Starts
	 * freigeben. Der Worker ist durch cmd_lock serialisiert. */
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

	/* Kernel 7.0 hat kein can_start(): open_candev() ruft den Mode-
	 * Callback nicht. Jedes up startet deshalb explizit mit 0x25 die FW
	 * neu (Counter-Clear und Bitrate) und setzt channel_up erst nach
	 * Erfolg. Ein fehlgeschlagener Start darf kein operatives up sein. */
	ret = xlcan_do_set_mode(ndev, CAN_MODE_START);
	if (ret) {
		/* Auch ein fehlgeschlagener Re-Start beendet die alte
		 * Start-Historie: danach UNKNOWN statt irrefuehrend STOPPED. */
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
	/* Kernel 7.0: close_candev() ruft weder can_stop() noch MODE_STOP.
	 * Der Stop bleibt host-seitig ohne 0x25; diag-Invalidation bleibt
	 * im STOP-Zweig. Ein Fehler darf den Stop nicht abbrechen. */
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

	/* Queue und Wakeup sind gegen xlcan_worker_stop() serialisiert:
	 * nach dem Stop kann kein Frame mehr auf einen toten Worker warten
	 * und kein wake_up_process() einen freigegebenen task_struct treffen. */
	mutex_lock(&usb->worker_lock);
	if (usb->disconnecting || !usb->worker ||
	    skb_queue_len(&priv->txq) >= XLCAN_TXQ_MAX) {
		mutex_unlock(&usb->worker_lock);
		dev_kfree_skb(skb);
		ndev->stats.tx_dropped++;
		return NETDEV_TX_OK;
	}
	/* Der Worker benutzt das erste cb-Byte als endlichen Retry-Zaehler. */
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
		/* Werte der vorherigen Laufphase sind nach Re-Init nicht mehr
		 * aktuell; cmd_lock serialisiert auch den Seqcount-Writer. */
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
		/* v0.1-Grenze (dokumentiert): Stop wirkt NUR host-seitig.
		 * op 0x25 kennt kein "zu" - der CAN-Controller bleibt
		 * on-bus. Flags Bit 1 steuert seit FW v0.3 die Bus-Off-
		 * Policy, nicht den Stop. */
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

	/* v0.1: Wir reichen die NOMINALE Bitrate an die FW weiter, die
	 * ihrerseits BTR0/BTR1 aus 8 MHz ableitet (can_init_channel).
	 * Gleiche Bitrate, evtl. abweichender Sample-Point (FW-Wahl) -
	 * dokumentierte Grenze; FW-Erweiterung mit use_raw_btr ist fuer
	 * Phase 2 vorgesehen (can_config_t hat die Felder bereits). */
	priv->cur_bitrate = bitrate;
	if (priv->channel_up && netif_running(ndev)) {
		mutex_lock(&priv->usb->cmd_lock);
		/* Auch dieser 0x25-Reinit macht den bisherigen Snapshot alt. */
		xlcan_diag_invalidate(priv);
		ret = xlcan_fw_config(priv, bitrate);
		mutex_unlock(&priv->usb->cmd_lock);
	}
	return ret;
}

/* channel_up bedeutet "op 0x25 war erfolgreich", nicht "netdev laeuft".
 * Erst die Kombination mit netif_running() ist der aktive Kanal. So bleibt
 * nach einem bewussten Stop channel_up als Historie fuer STOPPED erhalten. */
static bool xlcan_channel_active(struct xlcan_priv *priv)
{
	return priv->channel_up && netif_running(priv->netdev);
}

/* IFLA_CAN_BERR_COUNTER: SJA1000 TXERR/RXERR, 0..255. Basis fuer
 * "ip -details" (ERROR-ACTIVE/-WARNING/-PASSIVE, BUS_OFF). */
static int xlcan_do_get_berr_counter(const struct net_device *ndev,
				     struct can_berr_counter *bec)
{
	struct xlcan_priv *priv = netdev_priv(ndev);
	unsigned int seq;
	u8 txerr, rxerr;
	bool valid;

	if (!xlcan_channel_active(priv))
		/* Keine erfundenen Nullwerte fuer inaktive Kanaele. */
		return -EOPNOTSUPP;

	/* Nur der Poller-Snapshot; hier niemals URB-Sync oder Sleep. */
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
		/* UAPI kennt kein CAN_STATE_UNKNOWN. CAN_STATE_MAX ist der
		 * Unknown-Sentinel; nach erfolgreicher Start-Historie ist der
		 * Kanal dagegen nachweislich bewusst gestoppt. */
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
	/* .ndo_change_mtu: entfaellt seit Kernel ~7.0 (can_change_mtu()
	 * wurde entfernt); die MTU-Pruefung CAN_MTU/CANFD_MTU macht der
	 * Netdev-Kern ueber min_mtu/max_mtu, die alloc_candev setzt. */
};

/* SJA1000 @ 8 MHz - identisch zur gs-usb-BT_CONST-Antwort, die in
 * ep0_probe.c gegen den Mainline-Layout verifiziert wurde (tseg1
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

/* ---- USB-Glue ----------------------------------------------------------- */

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

/* Neu-Ops und TX-Wakeups sehen ab hier disconnecting/NULL. Da jedes
 * wake_up_process() unter worker_lock erfolgt, kann kein Aufrufer den
 * alten task_struct noch benutzen, waehrend kthread_stop() ihn freigibt.
 * Der Lock wird vor dem Warten auf den Worker bewusst wieder geloest. */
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

	/* GATE 1: aktive USB-Konfiguration. Der Bootcode laeuft in
	 * Config 1, unsere FW in Config 2 (bewiesene USB-Protokollfakten).
	 * Config-Wechsel NUR als async Request aus der Probe (v0.1q)
	 * und NUR auf dem BOOTCODE vor dem FW-Start: fwloader beweist
	 * 1->2 auf dem Bootcode als etablierten Weg (open_device()
	 * normalisiert immer auf 2); set_configuration auf der
	 * LAUFENDEN FW bleibt verboten (m-Kette-Wedge-Beweis).
	 * Grund: Der FW-Load muss in einer Config-2-Session laufen,
	 * denn die gestartete FW bedient Config-2-Endpoints OHNE
	 * Re-Enumerierung (fwloader-Requery-Beweis; v0.1n/p liefen
	 * in Config 1 => Geraet taub nach dem Start). */
	if (!udev->actconfig ||
	    udev->actconfig->desc.bConfigurationValue != XLCAN_CFG_REQUIRED) {
		int cfg = udev->actconfig ?
			udev->actconfig->desc.bConfigurationValue : -1;

		if (cfg == 1 && fw_load) {
			/* Kernel >= 7.0: Signatur ohne struct usb_driver. */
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

	/* Config 2 aktiv: laeuft hier der BOOTCODE (FW fehlt nach
	 * Replug), laden wir openfw JETZT - fwloader-aquivalente
	 * Session komplett in Config 2 (v0.1q). Danach binden wir
	 * im SELBEN Probe: keine Re-Enumerierung noetig. */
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
			/* USB-Neuinit der FW: erstes Exchange kann
			 * durch Toggle-Paritaet verloren gehen
			 * (fwloader-Beweis) - kurze Pause. */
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

	/* CH0 wird vor dem Ident-Dialog als Transportkontext benoetigt.
	 * CH1 wird erst nach bestandenem FW-Gate (>= 0.20) alloziert. */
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

	/* GATE 2: Ident-Dialog (op 0x33). Gleiche VID/PID fuer Bootcode
	 * und FW - nur binden, wenn UNSERE FW antwortet. Mit Retry:
	 * direkt nach dem FW-Start kann das erste Exchange verloren
	 * gehen (USB-Neuinit, Toggle-Paritaet; fwloader requery 4x). */
	for (int ident_try = 0; ; ident_try++) {
		mutex_lock(&usb->cmd_lock);
		/* xlcan_xfer() drainiert bei need_drain und bricht bei einem
		 * fehlgeschlagenen Drain ab, bevor ein neues Kommando geht. */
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

	/* Prefix-Gate bestand: jetzt Fail-closed auf das Protokoll-Minimum
	 * FW >= 0.20 pruefen. Einziger zulaessiger Suffix: "-selftest".
	 * Aeltere FW sprechen das neue OP-0x21-Format nicht und werden
	 * ausdruecklich nicht kompatibel betrieben. */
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
		/* Kernel ~7.0: can_priv.clock_freq ist zu can.clock.freq
		 * geworden (gruppiertes struct can_clock). */
		priv->can.clock.freq = 8000000;
		SET_NETDEV_DEV(ndev, &intf->dev);
	}

	/* Genau ein Worker fuer beide Netdevs; CH0 bleibt als
	 * Transportkontext bis nach kthread_stop() alloziert. */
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
		/* Option B: kein treiberseitiges Echo-SKB. Der CAN-Core-Local-
		 * Loopback bleibt Standard; ein FW-RX-Echo kommt nur bei HW-
		 * Loopback ON zusaetzlich hinzu. */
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
	/* Sofort aktive RX-URBs abbrechen, damit ein wartender Worker
	 * nicht bis zum Timeout in einer Completion haengt. */
	xlcan_rx_urb_kill(usb);
	/* Zuerst neue Ops/TX sperren und den einzigen Producer von TX/RX/
	 * Error-Frames stoppen, erst danach die Netdevs abmelden. Der
	 * Worker-Pointer ist dabei bereits unter worker_lock genullt. */
	xlcan_worker_stop(usb);
	for (i = 0; i < usb->num_channels; i++) {
		if (usb->channels[i])
			unregister_candev(usb->channels[i]->netdev);
	}
	/* Der Worker ist jetzt der letzte mögliche Submit-Producer. Der
	 * erneute Kill im Free-Pfad schliesst einen Submit-Race waehrend
	 * des Stopps aus; erst danach duerfen URB und usb freigegeben
	 * werden (kein Completion nach free = UAF). */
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
	{ }					/* Terminierung		*/
};
MODULE_DEVICE_TABLE(usb, xlcan_usb_ids);

static struct usb_driver xlcan_usb_driver = {
	.name			= KBUILD_MODNAME,
	.probe			= xlcan_probe,
	.disconnect		= xlcan_disconnect,
	.id_table		= xlcan_usb_ids,
};

module_usb_driver(xlcan_usb_driver);
