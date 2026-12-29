/* Internal cross-TU declarations for the candriver module split. */
#ifndef CANCASE_CANDRIVER_INTERNAL_H
#define CANCASE_CANDRIVER_INTERNAL_H

#include "cancase/candriver.h"

/* ---- SJA1000 PeliCAN register offsets ----------------------------------- */
#define SJA_MOD   0x00
#define SJA_CMR   0x01
#define SJA_SR    0x02
#define SJA_IR    0x03
#define SJA_IER   0x04
#define SJA_BTR0  0x06
#define SJA_BTR1  0x07
#define SJA_OCR   0x08
#define SJA_ALC   0x0B
#define SJA_ECC   0x0C
#define SJA_EWLR  0x0D
#define SJA_RXERR 0x0E
#define SJA_TXERR 0x0F
#define SJA_CDR   0x1F
#define SJA_WIN   0x10   /* TXB/RXB window: FI, ID, data */

/* SJA IRQ enable: 0xA7 ohne EIE (Bit 0x04) = 0xA3. Der Error-Warning-
 * Interrupt haelt die INT-Leitung bei REC>=96 sonst daueraktiv; die
 * Warning-Information bleibt ueber 0x46-Polling verfuegbar. Eine
 * Wiedereinfuehrung von EIE erfordert ein separates AIC-Review.
 * CANCASE_SJA_IRQ=0 maskiert weiterhin alle SJA-Interrupts. */
#ifndef CANCASE_SJA_IRQ
#define CANCASE_SJA_IRQ 1
#endif
/* RX mode: 1 = full frame read+release (default), 0 = SR-only discriminator */
#ifndef CANCASE_RXMODE
#define CANCASE_RXMODE 1
#endif
#if CANCASE_SJA_IRQ
#define CANCASE_SJA_IER 0xA3u
#else
#define CANCASE_SJA_IER 0x00u
#endif

/* MOD bits */
#define MOD_RM    0x01
#define MOD_LOM   0x02
#define MOD_STM   0x04
#define MOD_AFM   0x08
/* CMR codes */
#define CMR_TR    0x01   /* transmit, auto-retry (production)  */
#define CMR_SS    0x03   /* single shot (diagnostics only)     */
#define CMR_RRB   0x04   /* release RX buffer: ALWAYS after RX */
#define CMR_CDO   0x08   /* clear data overrun                 */
#define CMR_AT    0x02   /* abort transmit                     */
#define CMR_SRR   0x10   /* self reception request (loopback)  */
/* SR bits */
#define SR_RBS    0x01
#define SR_DOS    0x02
#define SR_TBS    0x04
#define SR_TCS    0x08
#define SR_TS     0x20
#define SR_ES     0x40
#define SR_BS     0x80
/* IR bits, AN97076 PeliCAN: RI/TI/DOI/WUI/EPI/BEI/ALI/EWI.
 * Die alten Namen waren falsch: 0x20 ist BEI, 0x80 ist EWI; 0x10 ist EPI.
 * IER ist seit v0.12 0xA3: EIE bleibt bis zum AIC-Review deaktiviert. */
#define IR_RI     0x01
#define IR_TI     0x02
#define IR_DOI    0x04
#define IR_WUI    0x08
#define IR_EPI    0x10
#define IR_BEI    0x20
#define IR_ALI    0x40
#define IR_EWI    0x80

/* Ein klassischer Frame ist auch bei 125 kbit/s deutlich kürzer als
 * 10 ms. Auto-Retry ohne ACK kann länger dauern; dann meldet der
 * Completion-Timeout den weiterhin nicht bestaetigten Sendeversuch. */
#define CAN_TX_COMPLETION_POLLS 10u

void hal_read_pace(void);

/* READ PACING (9.41.4, stage-29 finding): bursts of SJA reads return
 * stale values. v1.07 hardware A/B: FULL read pacing broke bring-up
 * (silent init hang, fwloader "no 0x33 answer"), so pacing is selective:
 * - CANCASE_NO_READPACE: no pacing at all (A/B reference)
 * - default: paced reads in the hot poll paths only (can_poll_frame,
 *   can_get_status, TBS poll); init keeps its proven explicit timing. */
#ifdef HOST_TESTS
#define SJA_READ(ch, reg)     (hal_read_pace(), host_sja_read((ch), (reg)))
#define SJA_WRITE(ch, reg, v) do { host_sja_write((ch), (reg), (v)); \
                                   hal_read_pace(); } while (0)
#else
#ifdef CANCASE_NO_READPACE
#define SJA_READ(ch, reg)     (*(volatile uint8_t *)(SJA_BASE(ch) + (reg)))
#else
#define SJA_READ(ch, reg)     (hal_read_pace(), \
                               *(volatile uint8_t *)(SJA_BASE(ch) + (reg)))
#endif
#define SJA_WRITE(ch, reg, v) do { *(volatile uint8_t *)(SJA_BASE(ch) + (reg)) = (v); \
                                   hal_read_pace(); } while (0)
#endif

/* Init-Gates bleiben im Ziel die bewährten direkten, ungepaceten Zugriffe.
 * Nur der Host-Mock leitet sie fuer deterministische Fehlerinjektion um. */
#ifdef HOST_TESTS
#define SJA_INIT_READ(ch, reg)   SJA_READ((ch), (reg))
#define SJA_INIT_WRITE(ch, reg, v) SJA_WRITE((ch), (reg), (v))
#else
#define SJA_INIT_READ(ch, reg)   (*(volatile uint8_t *)(SJA_BASE(ch) + (reg)))
#define SJA_INIT_WRITE(ch, reg, v) do { \
    *(volatile uint8_t *)(SJA_BASE(ch) + (reg)) = (v); } while (0)
#endif

typedef struct {
    can_state_t           state;
    can_error_state_t     err;
    can_busoff_policy_t   busoff_policy;
    bool                  loopback;
    uint32_t              rx_count, tx_count, busoff_count;
    uint32_t              rx_led_event_count, tx_led_event_count;
    uint32_t              err_led_event_count;
    uint32_t              rx_led_event_ms, tx_led_event_ms, err_led_event_ms;
    uint32_t              bus_error_count, arb_lost_count, overrun_count;
    uint32_t              err_passive_count, err_warning_count;
    uint8_t               last_ecc, last_alc;
    can_tx_trace_t        tx_trace;
} chan_ctx_t;

extern chan_ctx_t ctx[2];

/* Gemeinsamer SJA-Snapshot fuer Status und TX-Completion. ALC/ECC stehen
 * vor IR (AN97076); diese Funktion enthaelt den EINZIGEN IR-Read, weil
 * das Register clear-on-read ist. */
typedef struct {
    uint8_t alc, ecc, ir, sr, txerr, rxerr;
} can_reg_snapshot_t;

/* Cross-TU functions; all other helpers remain private to their module. */
int sja_rm_leave(can_channel_t ch);
int sja_rm_toggle(can_channel_t ch);
int engine_channel_start(can_channel_t ch);
void can_channel_teardown(can_channel_t ch);
void can_channel_fail_stop(can_channel_t ch);
int can_verify_start_counters(can_channel_t ch);
void can_sample_and_decode(can_channel_t ch, can_reg_snapshot_t *s);
void can_tx_trace_copy(can_tx_trace_t *dst, const can_tx_trace_t *src);

#endif /* CANCASE_CANDRIVER_INTERNAL_H */
