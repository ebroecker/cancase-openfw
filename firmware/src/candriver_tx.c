/* candriver_tx.c, Layer 2. SJA1000 PeliCAN recipes, oracle-verified. */
#include "cancase/candriver_internal.h"
#include "cancase/led.h"

static void can_sample_registers(can_channel_t ch, can_reg_snapshot_t *s)
{
    s->alc = SJA_READ(ch, SJA_ALC);
    s->ecc = SJA_READ(ch, SJA_ECC);
    s->ir = SJA_READ(ch, SJA_IR);
    s->sr = SJA_READ(ch, SJA_SR);
    s->txerr = SJA_READ(ch, SJA_TXERR);
    s->rxerr = SJA_READ(ch, SJA_RXERR);
}

static can_error_state_t can_error_from_snapshot(const can_reg_snapshot_t *s)
{
    if (s->sr & SR_BS) return CAN_BUSOFF;
    return can_error_state_from_counters(s->txerr, s->rxerr);
}

static void can_decode_events(can_channel_t ch, const can_reg_snapshot_t *s)
{
    can_error_state_t previous_err = ctx[ch].err;
    can_error_state_t current_err;

    if (s->ir & IR_BEI) ctx[ch].bus_error_count++;
    if (s->ir & IR_ALI) ctx[ch].arb_lost_count++;
    if (s->ir & IR_DOI) ctx[ch].overrun_count++;
    if (s->ir & IR_EPI) ctx[ch].err_passive_count++;
    if (s->ir & IR_EWI) ctx[ch].err_warning_count++;
    if (s->ir & (IR_DOI | IR_EPI | IR_BEI | IR_ALI | IR_EWI)) {
        ctx[ch].last_ecc = s->ecc;
        ctx[ch].last_alc = s->alc;
    }
    current_err = can_error_from_snapshot(s);
    ctx[ch].err = current_err;
    if ((s->ir & IR_BEI) ||
        (current_err != previous_err && current_err != CAN_ERR_ACTIVE)) {
        ctx[ch].err_led_event_ms = LED_EVENT_MS;
        ctx[ch].err_led_event_count++;
        LED_SET_RAW(ch, LED_ERR);
    }
}

void can_sample_and_decode(can_channel_t ch, can_reg_snapshot_t *s)
{
    can_sample_registers(ch, s);
    can_decode_events(ch, s);
}

/* Freestanding ohne libc: keine Struct-Zuweisung, aus der GCC memcpy
 * machen koennte. */
void can_tx_trace_copy(can_tx_trace_t *dst, const can_tx_trace_t *src)
{
    dst->sequence = src->sequence;
    dst->sr = src->sr;
    dst->ir = src->ir;
    dst->ecc = src->ecc;
    dst->err = src->err;
    dst->tec_before = src->tec_before;
    dst->tec_after = src->tec_after;
    dst->rxerr_after = src->rxerr_after;
    dst->rc = src->rc;
    dst->polls = src->polls;
    dst->valid = src->valid;
}

/* Nach CMR_AT muss die Sendung tatsaechlich verschwunden sein: TBS=1 und
 * TS=0. Der Poll ist bewusst endlich und wird pro Aufruf hoechstens zweimal
 * benutzt (direkter Verify und ein eskalierter Verify). */
static bool can_tx_release_poll(can_channel_t ch)
{
    unsigned k;

    for (k = 0; k < 10u; k++) {
        uint8_t sr = SJA_READ(ch, SJA_SR);
        if ((sr & (SR_TBS | SR_TS)) == SR_TBS) return true;
        hal_busy_wait_ms(1);
    }
    return false;
}

/* ---- data path ---------------------------------------------------------- */
static int can_send_frame_capped(can_channel_t ch, const can_frame_t *f);

int can_send_frame(can_channel_t ch, const can_frame_t *f)
{
    if (ctx[ch].state != CAN_ST_OPERATIONAL) return CAN_TX_ERR_STATE;
    if (!f) return CAN_TX_ERR_STATE;
    /* Phase B: TX copy loops must use the capped DLC (can_fi_from_frame
     * caps, but the data loops below used f->dlc raw — a dlc>8 frame from
     * a malformed host line would write past win[3+7/win[5+7]). */
    {
        can_frame_t g = *f;
        if (g.dlc > 8u) g.dlc = 8u;
        return can_send_frame_capped(ch, &g);
    }
}

static int can_send_frame_capped(can_channel_t ch, const can_frame_t *f)
{
    uint8_t sr = 0;
    uint8_t tec_before;
    unsigned k;

    /* TBS poll with timeout (10 x ~1 ms), proven P26-style pacing */
    for (k = 0; k < 10u; k++) {
        sr = SJA_READ(ch, SJA_SR);
        if (sr & SR_TBS) break;
        hal_busy_wait_ms(1);
    }
    if (!(sr & SR_TBS)) return CAN_TX_ERR_TBS_TIMEOUT;

    volatile uint8_t *win = (volatile uint8_t *)(SJA_BASE(ch) + SJA_WIN);
    win[0] = can_fi_from_frame(f);
    if (f->extended) {
        uint32_t v = f->id << 3;
        win[1] = (uint8_t)(v >> 24); win[2] = (uint8_t)(v >> 16);
        win[3] = (uint8_t)(v >> 8);  win[4] = (uint8_t)v;
        if (!f->rtr) for (int i = 0; i < f->dlc; i++) win[5 + i] = f->data[i];
    } else {
        uint16_t v = (uint16_t)(f->id << 5);
        win[1] = (uint8_t)(v >> 8); win[2] = (uint8_t)v;
        if (!f->rtr) for (int i = 0; i < f->dlc; i++) win[3 + i] = f->data[i];
    }

    /* NUR lesen: TEC/REC duerfen laut AN97076 nur im Reset Mode
     * geschrieben werden. Der Hardware-Zaehler bleibt die einzige Quelle. */
    tec_before = SJA_READ(ch, SJA_TXERR);
    /* Loopback benötigt STM + SRR; die zurückkommenden Frames laufen
     * über can_poll_frame() in den normalen RX-Pfad (op 0x21). */
    SJA_WRITE(ch, SJA_CMR, ctx[ch].loopback ? CMR_SRR : CMR_TR);
    ctx[ch].tx_count++;                 /* Submission, nicht Erfolg */

    /* Diagnose und echte Completion: nach CMR auf TCS/BS warten. Ein
     * Timeout ist "nicht bestaetigt", weil Auto-Retry noch laufen kann. */
    {
        can_reg_snapshot_t s;
        can_tx_trace_t trace;
        uint8_t polls = 0;
        int rc;

        sr = 0;
        for (k = 0; k < CAN_TX_COMPLETION_POLLS; k++) {
            polls++;
            sr = SJA_READ(ch, SJA_SR);
            if (sr & (SR_TCS | SR_BS)) break;
            hal_busy_wait_ms(1);
        }

        /* ECC vor IR; der gemeinsame Sampler dekodiert zugleich alle
         * inzwischen pending Fehlerereignisse genau einmal. */
        can_sample_and_decode(ch, &s);
        if (s.sr & SR_BS)
            rc = CAN_TX_ERR_BUSOFF;
        else if ((s.sr & SR_TCS) && (s.ir & IR_TI) &&
                 s.txerr < 128u)
            /* TI allein ist kein Erfolg (kann auch Abort melden); BEI kann
             * von RX oder einem frueheren Fehler stammen und vetoed ein
             * bestaedigtes TCS+TI nicht. RXERR beeinflusst das TX-Verdikt
             * ebenfalls nicht; es bleibt nur im Status/err-state massgebend. */
            rc = CAN_TX_OK;
        else if ((s.ir & IR_TI) && !(s.sr & SR_TCS))
            rc = CAN_TX_ERR_NOT_CONFIRMED;  /* Abort: TI, aber TCS incomplete */
        else if (s.ir & IR_BEI)
            rc = CAN_TX_ERR_BUS;
        else if (!(s.sr & SR_TCS))
            rc = CAN_TX_ERR_COMPLETION_TIMEOUT;
        else
            /* PROJEKT-BEWIS v0.99: Error-passive bricht ohne Retransmission
             * ab; TCS/TI ist dann Abort-Bestaetigung, kein Sendeerfolg. */
            rc = CAN_TX_ERR_NOT_CONFIRMED;

        if (rc == CAN_TX_OK) {
            ctx[ch].tx_led_event_ms = LED_EVENT_MS;
            ctx[ch].tx_led_event_count++;
            LED_SET_RAW(ch, LED_TX);
        }

        trace.sequence = ctx[ch].tx_trace.sequence + 1u;
        trace.sr = s.sr;
        trace.ir = s.ir;
        trace.ecc = s.ecc;
        trace.err = (uint8_t)ctx[ch].err;
        trace.tec_before = tec_before;
        trace.tec_after = s.txerr;
        trace.rxerr_after = s.rxerr;
        trace.rc = (int8_t)rc;
        trace.polls = polls;
        trace.valid = 1u;
        can_tx_trace_copy(&ctx[ch].tx_trace, &trace);
        if ((rc == CAN_TX_ERR_COMPLETION_TIMEOUT ||
             rc == CAN_TX_ERR_BUS) &&
            polls == CAN_TX_COMPLETION_POLLS &&
            !(s.sr & (SR_TCS | SR_BS))) {
            /* TIMEOUT und BUS bei nie gesetztem TCS bedeuten jeweils,
             * dass die Sendung noch im Auto-Retry haengt. Der Trace bleibt
             * der Stand VOR dem Abort. AT allein ist im Transmit-Status
             * nicht ausreichend: erst TBS/TS verifizieren. */
            SJA_WRITE(ch, SJA_CMR, CMR_AT);
            if (!can_tx_release_poll(ch)) {
                /* Genau eine Teardown-Eskalation pro can_send_frame(). */
                can_channel_teardown(ch);
                hal_transceiver_enable(ch);
                if (!can_tx_release_poll(ch)) {
                    /* Option b (v0.13): letzte, ebenfalls genau einmalige
                     * Stufe. Der RM-Toggle endet im RM; vor dem operativen
                     * TBS/TS-Verify wird er deshalb wieder verlassen. */
                    if (sja_rm_toggle(ch) || sja_rm_leave(ch))
                        can_channel_fail_stop(ch);
                    else
                        /* Nur nach nachweislichem RM-Austritt darf der
                         * operative TBS/TS-Verify laufen. */
                        (void)can_tx_release_poll(ch);
                }
            }
        }
        return rc;
    }
}

bool can_poll_frame(can_channel_t ch, can_frame_t *out)
{
    /* Phase B: background RX must not touch the SJA window when the
     * channel was never initialized (CAN_ST_OFF) — un-gated window reads
     * in task_can_rx were a suspect for the bring-up wedges. */
    if (ctx[ch].state == CAN_ST_OFF) return false;
    uint8_t sr = SJA_READ(ch, SJA_SR);
    if (sr & SR_DOS) SJA_WRITE(ch, SJA_CMR, CMR_CDO);   /* overrun: clear */
    if (!(sr & SR_RBS)) return false;
#if CANCASE_RXMODE == 0
    /* A/B discriminator: SR-only. Do NOT read the RXB window and do NOT
     * release (RRB); the frame stays in the SJA RX FIFO. If the engine
     * USB still dies with this build, the trigger is the frame arrival
     * itself, not the window access. */
    ctx[ch].rx_count++;
    return false;
#endif

    volatile uint8_t *win = (volatile uint8_t *)(SJA_BASE(ch) + SJA_WIN);
    hal_read_pace();
    uint8_t fi = win[0];
    out->extended = (fi >> 7) & 1;
    out->rtr      = (fi >> 6) & 1;
    out->dlc      = can_dlc_from_fi(fi);
    out->ltick    = hal_ltick();
#if CANCASE_RXMODE != 3
    /* RXMODE 2: window read WITHOUT RRB (FIFO never released) — isolates
     * the window read from the release command. RXMODE 3: RRB without
     * window read. Default 1: read + release (proven bring-up shape). */
    if (out->extended) {
        can_decode_ext_id(win, &out->id);
        if (!out->rtr) for (int i = 0; i < out->dlc; i++) out->data[i] = win[5 + i];
    } else {
        can_decode_std_id(win, &out->id);
        if (!out->rtr) for (int i = 0; i < out->dlc; i++) out->data[i] = win[3 + i];
    }
#endif
#if CANCASE_RXMODE != 2
    SJA_WRITE(ch, SJA_CMR, CMR_RRB);    /* ALWAYS release the RX buffer */
#endif
    ctx[ch].rx_count++;
    ctx[ch].rx_led_event_ms = LED_EVENT_MS;
    ctx[ch].rx_led_event_count++;
    LED_SET_RAW(ch, LED_RX);
    return true;
}
