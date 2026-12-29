/* candriver_status.c, Layer 2. SJA1000 PeliCAN recipes, oracle-verified. */
#include "cancase/candriver_internal.h"

/* ---- status / recovery -------------------------------------------------- */
/* Gemeinsame RAM-Felder; Registerwerte werden vom Aufrufer gesetzt. */
static void can_status_from_ctx(can_channel_t ch, can_status_t *out)
{
    out->rx_count = ctx[ch].rx_count;
    out->tx_count = ctx[ch].tx_count;
    out->busoff_count = ctx[ch].busoff_count;
    out->bus_error_count = ctx[ch].bus_error_count;
    out->arb_lost_count = ctx[ch].arb_lost_count;
    out->overrun_count = ctx[ch].overrun_count;
    out->err_passive_count = ctx[ch].err_passive_count;
    out->err_warning_count = ctx[ch].err_warning_count;
    out->last_ecc = ctx[ch].last_ecc;
    out->last_alc = ctx[ch].last_alc;
    out->state = ctx[ch].state;
}

/* Phase D/transport: RAM-only status snapshot — NO SJA access at all.
 * Register fields (sr/ir/txerr/rxerr) are 0 and NOT valid here; use
 * can_get_status() for real register reads. */
void can_get_status_ram(can_channel_t ch, can_status_t *out)
{
    out->err = ctx[ch].err; out->ir = 0; out->sr = 0;
    out->txerr = 0; out->rxerr = 0; out->ltick = hal_ltick();
    can_status_from_ctx(ch, out);
}

void can_get_tx_trace(can_channel_t ch, can_tx_trace_t *out)
{
    /* Bewusst RAM-only: ein Diagnoseabruf darf kein zweites IR-Read
     * ausloesen und den Completion-Snapshot nicht veraendern. */
    can_tx_trace_copy(out, &ctx[ch].tx_trace);
}

void can_get_status(can_channel_t ch, can_status_t *out)
{
    if (ctx[ch].state == CAN_ST_OFF) {
        /* Phase B: no SJA access for a never-initialized channel; the
         * report stays truthful (state OFF, counts, no register data). */
        ctx[ch].err = CAN_ERR_ACTIVE;
        out->err = CAN_ERR_ACTIVE; out->ir = 0; out->sr = 0;
        out->txerr = 0; out->rxerr = 0; out->ltick = hal_ltick();
        can_status_from_ctx(ch, out);
        return;
    }
    {
        can_reg_snapshot_t s;
        can_sample_and_decode(ch, &s);
        out->ir = s.ir;
        out->sr = s.sr;
        out->txerr = s.txerr;
        out->rxerr = s.rxerr;
        out->err = ctx[ch].err;
        out->ltick = hal_ltick();
        can_status_from_ctx(ch, out);
    }
}

int can_busoff_recovery(can_channel_t ch)
{
    /* 11.3 mirror, oracle-proven end to end (v1.02..v1.05) */
    ctx[ch].state = CAN_ST_BUSOFF_RECOVERING;
    SJA_WRITE(ch, SJA_CMR, CMR_AT);          /* abort pending TX   */
    hal_transceiver_disable(ch);             /* 0x2c424 mirror     */
    hal_busy_wait_ms(50);
    can_config_t cfg = { .bitrate = 500000 };  /* TODO keep channel cfg */
    int rc;

    if (sja_full_init(ch, &cfg)) return CAN_INIT_ERR_GENERIC;
    if (engine_channel_start(ch)) return CAN_INIT_ERR_GENERIC;
    rc = can_verify_start_counters(ch);
    if (rc) return rc;
    ctx[ch].state = CAN_ST_OPERATIONAL;
    ctx[ch].err = CAN_ERR_ACTIVE;
    ctx[ch].busoff_count++;
    return 0;
}

can_busoff_policy_t can_busoff_get_policy(can_channel_t ch) { return ctx[ch].busoff_policy; }

void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p) {
    ctx[ch].busoff_policy = p;
}

int  can_activate_irq_rx(can_channel_t ch, can_rx_cb_t cb) { (void)ch; (void)cb; return -1; /* TODO AIC 16/17 */ }
void can_deactivate_irq_rx(can_channel_t ch) { (void)ch; }
