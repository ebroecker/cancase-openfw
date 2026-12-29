/* candriver_core.c, Layer 2. SJA1000 PeliCAN recipes, oracle-verified.
 * Verification discipline baked in:
 *  - TX verified via SR/IR/TXERR (TXB readback is a stale mirror).
 *  - TCS/TI in error-passive is an abort, never a success proof.
 *  - paced register reads (burst reads return stale values).
 */
#include "cancase/candriver_internal.h"

/* READ PACING (9.41.4, stage-29 finding): bursts of SJA reads return
 * stale values AND destabilize the FPGA window / engine (openfw first
 * hardware run v1.07: un-paced MHz-rate SR polling by task_can_rx killed
 * the engine USB within seconds of the first RX frame). Every SJA access
 * is therefore followed by the proven ~75 us spin. */
void hal_read_pace(void) {
    volatile uint32_t n = 480u;
    while (n--) { }
}

chan_ctx_t ctx[2];

#ifdef HOST_TESTS
/* Nur für hermetische Host-Tests: Zustand und Zaehler ohne Hardware-Init
 * setzen/zuruecksetzen. Im Zielbuild nicht vorhanden. */
void can_test_reset(void)
{
    for (unsigned ch = 0; ch < 2; ch++)
        ctx[ch] = (chan_ctx_t){0};
}

void can_test_set_state(can_channel_t ch, can_state_t state)
{
    ctx[ch].state = state;
}

void can_test_set_loopback(can_channel_t ch, bool loopback)
{
    ctx[ch].loopback = loopback;
}
#endif

/* Pure helpers (host-testable) */

/* FI decode: DLC capped at 8 (SJA1000 FI bits 3:0; values 9..15 are
 * reserved and would overflow the 8-byte data copies downstream). */
uint8_t can_dlc_from_fi(uint8_t fi) {
    uint8_t dlc = fi & 0x0F;
    return (dlc > 8u) ? 8u : dlc;
}

uint8_t can_fi_from_frame(const can_frame_t *f) {
    uint8_t dlc = (f->dlc > 8u) ? 8u : f->dlc;   /* TX-side cap as well */
    return (uint8_t)(((f->extended ? 1u : 0u) << 7) |
                     ((f->rtr ? 1u : 0u) << 6) |
                     (dlc & 0x0F));
}

int can_decode_std_id(const volatile uint8_t *rxbuf, uint32_t *id) {
    /* window: [0]=FI, [1],[2]=ID hi/lo; std ID = (hi<<8|lo)>>5 */
    *id = (((uint32_t)rxbuf[1] << 8) | rxbuf[2]) >> 5;
    return 0;
}

int can_decode_ext_id(const volatile uint8_t *rxbuf, uint32_t *id) {
    /* window: [1..4] = ID bytes; ext ID = (b1<<24|b2<<16|b3<<8|b4)>>3 */
    uint32_t v = ((uint32_t)rxbuf[1] << 24) | ((uint32_t)rxbuf[2] << 16) |
                 ((uint32_t)rxbuf[3] << 8)  |  (uint32_t)rxbuf[4];
    *id = v >> 3;
    return 0;
}

can_error_state_t can_error_state_from(uint8_t txerr) {
    /* NOTE: at bus-off the register reads 127 (documented), but a live
     * error-active node can also be at 127. BUS-OFF is decided by SR.BS
     * in can_get_status(), never by TXERR alone. */
    return can_error_state_from_counters(txerr, 0);
}

can_error_state_t can_error_state_from_counters(uint8_t txerr, uint8_t rxerr) {
    if (txerr >= 128u || rxerr >= 128u) return CAN_ERR_PASSIVE;
    return CAN_ERR_ACTIVE;
}

uint8_t can_btr_for_bitrate(uint32_t bitrate, uint8_t *btr0, uint8_t *btr1) {
    /* 500k = 0x00/0x1C is oracle-verified. Others derived from the
     * AN97076 formula; verify on hardware before trusting them. */
    switch (bitrate) {
    case 500000: *btr0 = 0x00; *btr1 = 0x1C; return 0;
    case 1000000: *btr0 = 0x00; *btr1 = 0x14; return 0;  /* TODO verify */
    case 250000:  *btr0 = 0x01; *btr1 = 0x1C; return 0;  /* TODO verify */
    case 125000:  *btr0 = 0x03; *btr1 = 0x1C; return 0;  /* TODO verify */
    default: return 1;
    }
}

/* TEC/REC wie im bewährten 0x24-Pfad schreiben und sofort gepaced
 * zuruecklesen. Im Unterschied zu 0x24 bleibt die volle Init danach im RM;
 * 0x24 verlaesst ihn direkt nach diesen beiden Writes. */
static int sja_clear_counters_rm(can_channel_t ch)
{
    uint8_t tec, rec;

    SJA_WRITE(ch, SJA_TXERR, 0x00);
    SJA_WRITE(ch, SJA_RXERR, 0x00);
    tec = SJA_READ(ch, SJA_TXERR);
    rec = SJA_READ(ch, SJA_RXERR);
    return (tec == 0u && rec == 0u) ? 0 : -1;
}

/* Gepacedter RM-Austritt mit dem bewährten 10x5-ms-Gate. */
int sja_rm_leave(can_channel_t ch)
{
    unsigned k;

    SJA_WRITE(ch, SJA_MOD,
              (uint8_t)(SJA_READ(ch, SJA_MOD) & (uint8_t)~MOD_RM));
    for (k = 0; k < 10u; k++) {
        hal_busy_wait_ms(5);
        if (!(SJA_READ(ch, SJA_MOD) & MOD_RM)) break;
    }
    return (SJA_READ(ch, SJA_MOD) & MOD_RM) ? -1 : 0;
}

/* Gepacedter RM-Eintritt mit dem bewährten 10x1-ms-Gate. */
static int sja_rm_enter(can_channel_t ch)
{
    unsigned k;

    for (k = 0; k < 10u; k++) {
        SJA_WRITE(ch, SJA_MOD,
                  (uint8_t)(SJA_READ(ch, SJA_MOD) | MOD_RM));
        hal_busy_wait_ms(1);
        if (SJA_READ(ch, SJA_MOD) & MOD_RM) break;
    }
    return (SJA_READ(ch, SJA_MOD) & MOD_RM) ? 0 : -1;
}

/* Genau ein RM-Toggle fuer Counter-Retry und letzte Stall-Eskalation:
 * bewährte Leave/Enter-Gates wie 0x24 ueber gepacedte SJA-Zugriffe. */
int sja_rm_toggle(can_channel_t ch)
{
    if (sja_rm_leave(ch)) return -1;
    return sja_rm_enter(ch);
}

/* ---- SJA full init (recipe section 10.1 / stage-29 chain, proven) ------- */
/* Runs with the window ALREADY opened by hal_init (detect/harvest/restore).
 * Enters reset mode WITH poll (0x61), applies the proven register set in
 * proven order, clears TXERR/RXERR, LEAVES RM WITH POLL (0x62). Every error
 * leaves STOPPED; nach eigenem IER-Write werden IER und AIC zuerst sicher
 * abgeschaltet, damit kein IRQ-Sturm in den Superloop zurueckkehrt. */
int sja_full_init(can_channel_t ch, const can_config_t *cfg)
{
    volatile uint8_t *can = (volatile uint8_t *)(uintptr_t)SJA_BASE(ch);
    uint8_t btr0, btr1;
    unsigned k;
    bool ier_written = false;

    if (cfg->use_raw_btr) { btr0 = cfg->btr0; btr1 = cfg->btr1; }
    else if (can_btr_for_bitrate(cfg->bitrate, &btr0, &btr1)) goto fail;
    /* Triple-Sampling ist BTR1.SAM (Bit 7), nicht MOD. SAM ist nur
     * bis einschliesslich 500 kbit/s zulaessig. */
    if (cfg->triple_sampling && cfg->bitrate <= 500000u)
        btr1 |= 0x80u;

    /* RM entry WITH poll (proven: write |1, read back, 10 x 1 ms) */
    for (k = 0; k < 10u; k++) {
        SJA_INIT_WRITE(ch, SJA_MOD,
                       (uint8_t)(SJA_INIT_READ(ch, SJA_MOD) | MOD_RM));
        hal_busy_wait_ms(1);
        if (SJA_INIT_READ(ch, SJA_MOD) & MOD_RM) break;
    }
    if (!(SJA_INIT_READ(ch, SJA_MOD) & MOD_RM)) goto fail; /* 0x61 */

    can[SJA_CMR] = 0x04;                          /* proven start seq   */
    can[SJA_CMR] = 0x08;
    can[SJA_CMR] = 0x02;
    SJA_INIT_WRITE(ch, SJA_IER, CANCASE_SJA_IER); /* proven IRQ mask    */
    ier_written = true;
    can[SJA_OCR] = 0xDB;                          /* OEM output control */
    SJA_INIT_WRITE(ch, SJA_CDR, 0xC8);            /* CLKOff+CBP (OEM)   */
    if (!(SJA_INIT_READ(ch, SJA_CDR) & 0x80u)) goto fail; /* 0x60 */
    can[0x10] = 0; can[0x11] = 0; can[0x12] = 0; can[0x13] = 0;  /* ACR */
    can[0x14] = 0xFF; can[0x15] = 0xFF;           /* AMR: accept all    */
    can[0x16] = 0xFF; can[0x17] = 0xFF;
    /* AN97076 §5.2.1 erlaubt TEC/REC-Writes im Reset Mode. Der Readback
     * ist Pflicht: bei Abweichung gibt es genau einen RM-Toggle+Write-
     * Retry wird die Init ueber den sicheren Fehlerpfad abgebrochen. */
    if (sja_clear_counters_rm(ch) &&
        (sja_rm_toggle(ch) || sja_clear_counters_rm(ch)))
        goto fail;
    can[SJA_BTR0] = btr0;
    can[SJA_BTR1] = btr1;
    SJA_INIT_WRITE(ch, SJA_MOD,
                   (uint8_t)(SJA_INIT_READ(ch, SJA_MOD) | MOD_AFM));
    if (cfg->listen_only)
        SJA_INIT_WRITE(ch, SJA_MOD,
                       (uint8_t)(SJA_INIT_READ(ch, SJA_MOD) | MOD_LOM));
    /* STM allein ist kein Loopback: zum Selbst-Empfang wird beim TX
     * zusaetzlich CMR.SRR (self reception request) benoetigt. */
    if (cfg->loopback)
        SJA_INIT_WRITE(ch, SJA_MOD,
                       (uint8_t)(SJA_INIT_READ(ch, SJA_MOD) | MOD_STM));

    /* RM leave WITH poll (0x62) */
    SJA_INIT_WRITE(ch, SJA_MOD,
                   (uint8_t)(SJA_INIT_READ(ch, SJA_MOD) & (uint8_t)~MOD_RM));
    for (k = 0; k < 10u; k++) {
        hal_busy_wait_ms(5);
        if (!(SJA_INIT_READ(ch, SJA_MOD) & MOD_RM)) break;
    }
    if (SJA_INIT_READ(ch, SJA_MOD) & MOD_RM) goto fail; /* 0x62 */
    return 0;

fail:
    if (ier_written) {
        SJA_WRITE(ch, SJA_IER, 0x00);
        hal_aic_sja_clear(ch);
    }
    ctx[ch].state = CAN_ST_STOPPED;
    return -1;
}

int can_clear_error_counters(can_channel_t ch)
{
    unsigned k;

    if (ch != CAN_CH0 && ch != CAN_CH1) return -1;
    if (ctx[ch].state == CAN_ST_OFF) return -1;  /* kein SJA-Zugriff */

    /* Nur MOD und TEC/REC: keine BTR-/Filter-/IER-/CDR- oder Engine-
     * Zugriffe. Die Makros bilden dieselben Readback-Gates wie 0x61/0x62
     * und lassen den Host-Mock einen verweigerten RM-Eintritt simulieren. */
    for (k = 0; k < 10u; k++) {
        SJA_WRITE(ch, SJA_MOD,
                  (uint8_t)(SJA_READ(ch, SJA_MOD) | MOD_RM));
        hal_busy_wait_ms(1);
        if (SJA_READ(ch, SJA_MOD) & MOD_RM) break;
    }
    if (!(SJA_READ(ch, SJA_MOD) & MOD_RM)) return -1;

    SJA_WRITE(ch, SJA_TXERR, 0x00);
    SJA_WRITE(ch, SJA_RXERR, 0x00);

    SJA_WRITE(ch, SJA_MOD,
              (uint8_t)(SJA_READ(ch, SJA_MOD) & (uint8_t)~MOD_RM));
    for (k = 0; k < 10u; k++) {
        hal_busy_wait_ms(5);
        if (!(SJA_READ(ch, SJA_MOD) & MOD_RM)) break;
    }
    if (SJA_READ(ch, SJA_MOD) & MOD_RM) return -1;

    ctx[ch].err = CAN_ERR_ACTIVE;
    return 0;
}

/* ---- engine-side channel start (stage-29 chain, proven order) ----------- */
int engine_channel_start(can_channel_t ch)
{
    /* RM leave is done by sja_full_init (with poll). Then, in proven
     * order: line-mode nibble, e0 cleanup, transceiver enable, PIO pins,
     * GCH strobe, warm values, 0x2596c flow, channel doorbell, dances,
     * masks, GCH+0x06 strobe, SJA start, AIC clear, e6 lid. */
    volatile uint8_t *can = (volatile uint8_t *)(uintptr_t)SJA_BASE(ch);
    bool preserve_other = ctx[ch == CAN_CH0 ? CAN_CH1 : CAN_CH0].state !=
                          CAN_ST_OFF;

    /* Line-Mode-Nibble: ch0 = low, ch1 = high. Der ch0-Zugriff ist
     * bewährt und bleibt exakt unveraendert. */
    if (ch == CAN_CH0) {
        *eng16(0x0400000AUL) =
            (uint16_t)(*eng16(0x0400000AUL) & 0xFFF0u);
    } else {
        /* INTERPRETATION: ch1-Analogie zu ch0, hardware-zu-verifizieren.
         * High-Nibble auf 0 klarieren, low-Nibble (ch0) unangetastet. */
        *eng16(0x0400000AUL) =
            (uint16_t)(*eng16(0x0400000AUL) & 0xF0FFu);
    }
    hal_e0_cleanup();                              /* e0 &= ~0x400       */
    /* e6-Enable + 5 x 1 ms readbacks (proven poll block) */
    hal_transceiver_enable(ch);
    for (unsigned k = 0; k < 5u; k++) hal_busy_wait_ms(1);
    hal_pio_can_pins(ch);                          /* PIO_PDR 0x200<<ch  */
    /* INTERPRETATION: ch1-Analogie zu ch0, hardware-zu-verifizieren.
     * ch0 verwendet weiterhin exakt GCH(0)+0x06/0x0004. */
    *eng16(GCH(ch) + 0x06) = 0x0004u;              /* strobe (v0.76)     */
    hal_engine_warm_values(ch, preserve_other);       /* stage-8 mirror     */
    hal_engine_channel_flow(ch);                   /* 0x2596c mirror     */
    hal_doorbell_channel(ch);                      /* DB |= 0x100<<ch    */
    hal_engine_doorbell_dances();                  /* 0x2899c            */
    hal_engine_dir_masks(ch, preserve_other);      /* masks + GCH+6      */
    /* SJA start sequence (0x2d284 mirror) */
    can[SJA_CMR] = 0x04;
    can[SJA_CMR] = 0x08;
    can[SJA_CMR] = 0x02;
    can[SJA_IER] = CANCASE_SJA_IER;
    hal_aic_sja_clear(ch);                         /* ICCR 0x10000 @0x128*/
    /* THE LID: transceiver enable AFTER channel start (0x2c3a8 mirror) */
    hal_transceiver_enable(ch);
    return 0;
}

/* ---- public lifecycle --------------------------------------------------- */
void can_channel_teardown(can_channel_t ch)
{
    /* Gleiches Abriss-Muster wie can_busoff_recovery, ohne Statuswechsel. */
    SJA_WRITE(ch, SJA_CMR, CMR_AT);
    hal_transceiver_disable(ch);
    hal_busy_wait_ms(50);
}

/* Gemeinsamer sicherer Fehler-Stop: erst IRQ/Transceiver aus, dann RM
 * erzwingen. STOPPED ist nur mit RM gesetzt definiert; falls auch das
 * RM-Gate scheitert, sperrt OFF jeden weiteren SJA-Zugriff. */
void can_channel_fail_stop(can_channel_t ch)
{
    SJA_WRITE(ch, SJA_IER, 0x00);
    hal_aic_sja_clear(ch);
    hal_transceiver_disable(ch);
    ctx[ch].state = sja_rm_enter(ch) ? CAN_ST_OFF : CAN_ST_STOPPED;
}

/* Erst nach engine_channel_start ist der tatsaechlich operative Zustand
 * messbar. Ein später TEC/REC-Anstieg nach dem RM-Readback wird hier
 * erkannt. Genau ein Retry: RM-Toggle, Clear mit RM-Readback, RM-Exit und
 * erneuter LIVE-Read. Ein erneuter Fehler ist ein eigener Init-Fehlcode. */
int can_verify_start_counters(can_channel_t ch)
{
    uint8_t tec = SJA_READ(ch, SJA_TXERR);
    uint8_t rec = SJA_READ(ch, SJA_RXERR);

    if (tec == 0u && rec == 0u) return 0;
    if (!sja_rm_toggle(ch) && !sja_clear_counters_rm(ch) &&
        !sja_rm_leave(ch)) {
        tec = SJA_READ(ch, SJA_TXERR);
        rec = SJA_READ(ch, SJA_RXERR);
        if (tec == 0u && rec == 0u) return 0;
    }

    can_channel_fail_stop(ch);
    return CAN_INIT_ERR_COUNTER_VERIFY;
}

int can_init_channel(can_channel_t ch, const can_config_t *cfg)
{
    int rc;

    if (ch != CAN_CH0 && ch != CAN_CH1) return CAN_INIT_ERR_GENERIC;
    if (ctx[ch].state != CAN_ST_OFF && ctx[ch].state != CAN_ST_STOPPED)
        can_channel_teardown(ch);
    if (sja_full_init(ch, cfg)) return CAN_INIT_ERR_GENERIC;
    if (engine_channel_start(ch)) return CAN_INIT_ERR_GENERIC;
    rc = can_verify_start_counters(ch);
    if (rc) return rc;
    ctx[ch].state = cfg->listen_only ? CAN_ST_LISTEN_ONLY : CAN_ST_OPERATIONAL;
    ctx[ch].err = CAN_ERR_ACTIVE;       /* TEC/REC RM + Post-Start verifiziert */
    ctx[ch].loopback = cfg->loopback;
    ctx[ch].busoff_policy = CAN_BUSOFF_AUTO;
    return 0;
}

int can_set_state(can_channel_t ch, can_state_t st)
{
    /* TODO: legal-transition matrix (OFF->INIT->STOPPED->LOM->OP->BUSOFF);
     * transceiver follows the state via hal_transceiver_{en,dis}able */
    (void)ch; (void)st;
    return -1;  /* skeleton */
}

int can_set_baudrate(can_channel_t ch, uint32_t bitrate) {
    uint8_t b0, b1;
    if (ctx[ch].state != CAN_ST_STOPPED) return -1;      /* BTR only in RM */
    if (can_btr_for_bitrate(bitrate, &b0, &b1)) return -1;
    SJA_WRITE(ch, SJA_BTR0, b0);
    SJA_WRITE(ch, SJA_BTR1, b1);
    return 0;
}

int can_set_btr(can_channel_t ch, uint8_t btr0, uint8_t btr1) {
    if (ctx[ch].state != CAN_ST_STOPPED) return -1;
    SJA_WRITE(ch, SJA_BTR0, btr0);
    SJA_WRITE(ch, SJA_BTR1, btr1);
    return 0;
}

int can_set_filter(can_channel_t ch, uint32_t id, uint32_t mask, bool ext) {
    /* TODO: ACR/AMR single-filter program (MOD_AFM set, in RM) */
    (void)ch; (void)id; (void)mask; (void)ext;
    return -1;  /* skeleton */
}

void can_close_channel(can_channel_t ch)
{
    hal_transceiver_disable(ch);       /* 0x2c424 mirror: e6-clear FIRST */
    SJA_WRITE(ch, SJA_MOD, MOD_RM);
    ctx[ch].state = CAN_ST_OFF;
    ctx[ch].err = CAN_ERR_ACTIVE;
}
