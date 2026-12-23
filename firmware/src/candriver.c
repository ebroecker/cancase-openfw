/* candriver.c, Layer 2. SJA1000 PeliCAN recipes, oracle-verified.
 * Verification discipline baked in:
 *  - TX verified via SR/IR/TXERR (TXB readback is a stale mirror).
 *  - TCS/TI in error-passive is an abort, never a success proof.
 *  - paced register reads (burst reads return stale values).
 */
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

/* READ PACING (9.41.4, stage-29 finding): bursts of SJA reads return
 * stale values AND destabilize the FPGA window / engine (openfw first
 * hardware run v1.07: un-paced MHz-rate SR polling by task_can_rx killed
 * the engine USB within seconds of the first RX frame). Every SJA access
 * is therefore followed by the proven ~75 us spin. */
static void hal_read_pace(void) {
    volatile uint32_t n = 480u;
    while (n--) { }
}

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
    uint32_t              bus_error_count, arb_lost_count, overrun_count;
    uint32_t              err_passive_count, err_warning_count;
    uint8_t               last_ecc, last_alc;
    can_tx_trace_t        tx_trace;
} chan_ctx_t;

static chan_ctx_t ctx[2];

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
static int sja_rm_leave(can_channel_t ch)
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
static int sja_rm_toggle(can_channel_t ch)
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
static int engine_channel_start(can_channel_t ch)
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
static void can_channel_teardown(can_channel_t ch)
{
    /* Gleiches Abriss-Muster wie can_busoff_recovery, ohne Statuswechsel. */
    SJA_WRITE(ch, SJA_CMR, CMR_AT);
    hal_transceiver_disable(ch);
    hal_busy_wait_ms(50);
}

/* Gemeinsamer sicherer Fehler-Stop: erst IRQ/Transceiver aus, dann RM
 * erzwingen. STOPPED ist nur mit RM gesetzt definiert; falls auch das
 * RM-Gate scheitert, sperrt OFF jeden weiteren SJA-Zugriff. */
static void can_channel_fail_stop(can_channel_t ch)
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
static int can_verify_start_counters(can_channel_t ch)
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

#ifdef CANCASE_022_STAGE
/* Nur der explizite 0x22-Bisect-Pfad. Ohne CANCASE_022_STAGE wird diese
 * Funktion nicht kompiliert; Boot-Init, Recovery und der normale Op-Pfad
 * bleiben unveraendert. Stage 3 laesst absichtlich die Counter-Verify weg. */
#if CANCASE_022_STAGE < 0 || CANCASE_022_STAGE > 3
#error "CANCASE_022_STAGE muss 0..3 sein"
#endif
int can_init_channel_022(can_channel_t ch, const can_config_t *cfg)
{
    (void)cfg;  /* Stage 0/1 benoetigen die Konfiguration nicht. */
    if (ch != CAN_CH0 && ch != CAN_CH1) return CAN_INIT_ERR_GENERIC;
#if CANCASE_022_STAGE == 0
    return 0;                         /* nur Reply, keine CAN-Aktion */
#else
    if (ctx[ch].state != CAN_ST_OFF && ctx[ch].state != CAN_ST_STOPPED)
        can_channel_teardown(ch);
#if CANCASE_022_STAGE == 1
    return 0;                         /* nur Teardown */
#else
    if (sja_full_init(ch, cfg)) return CAN_INIT_ERR_GENERIC;
#if CANCASE_022_STAGE == 2
    ctx[ch].state = CAN_ST_STOPPED;   /* kein Engine-Start */
    return 0;
#else
    if (engine_channel_start(ch)) return CAN_INIT_ERR_GENERIC;
    ctx[ch].state = cfg->listen_only ? CAN_ST_LISTEN_ONLY : CAN_ST_OPERATIONAL;
    ctx[ch].err = CAN_ERR_ACTIVE;
    ctx[ch].loopback = cfg->loopback;
    ctx[ch].busoff_policy = CAN_BUSOFF_AUTO;
    return 0;                         /* bewusst ohne can_verify_start_counters */
#endif
#endif
#endif
}
#endif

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

/* Gemeinsamer SJA-Snapshot fuer Status und TX-Completion. ALC/ECC stehen
 * vor IR (AN97076); diese Funktion enthaelt den EINZIGEN IR-Read, weil
 * das Register clear-on-read ist. */
typedef struct {
    uint8_t alc, ecc, ir, sr, txerr, rxerr;
} can_reg_snapshot_t;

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
    if (s->ir & IR_BEI) ctx[ch].bus_error_count++;
    if (s->ir & IR_ALI) ctx[ch].arb_lost_count++;
    if (s->ir & IR_DOI) ctx[ch].overrun_count++;
    if (s->ir & IR_EPI) ctx[ch].err_passive_count++;
    if (s->ir & IR_EWI) ctx[ch].err_warning_count++;
    if (s->ir & (IR_DOI | IR_EPI | IR_BEI | IR_ALI | IR_EWI)) {
        ctx[ch].last_ecc = s->ecc;
        ctx[ch].last_alc = s->alc;
    }
    ctx[ch].err = can_error_from_snapshot(s);
}

static void can_sample_and_decode(can_channel_t ch, can_reg_snapshot_t *s)
{
    can_sample_registers(ch, s);
    can_decode_events(ch, s);
}

/* Freestanding ohne libc: keine Struct-Zuweisung, aus der GCC memcpy
 * machen koennte. */
static void can_tx_trace_copy(can_tx_trace_t *dst, const can_tx_trace_t *src)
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
    return true;
}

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
