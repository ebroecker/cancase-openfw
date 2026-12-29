/* board_hal.c, Layer 1. Engine bring-up, e6 transceiver, WDT, ltick-vts,
 * heartbeat. All sequences mirror verified original-firmware flows.
 */
#include "cancase/board_hal.h"
#include "cancase/candriver.h"

/* ---- calibrated busy-wait spin -------------------------------------------
 * v1.06 TAKT: ~6.39M loop iterations/s on-device (MCK ~19-26 MHz, 3-4
 * cycles/it), measured with the same 3-instruction-shaped loop below.
 * The volatile counter prevents removal; recalibrate with ltick whenever
 * build flags change (-O level shifts the cycle count!). */
volatile uint32_t hal_led_ms_now;
static uint32_t s_led_fraction;

void hal_busy_wait_ms(uint32_t ms)
{
    uint32_t wait_ms = ms;

    while (ms--) {
        volatile uint32_t n = 6390;   /* ~1 ms at the measured rate */
        while (n--) { }
    }
    hal_led_ms_now += wait_ms;        /* LED clock only; wait itself unchanged */
}

/* ---- watchdog ------------------------------------------------------------
 * v1.07 KORREKTUR: 0xFFFF8000 ist bei AT91X40 der SYSTEM TIMER (ST), kein
 * Watchdog. Die Bring-up-FW hat diese Register-Gruppe EXPLIZIT NIE
 * beschrieben ("die echten WD-Register @0xFFFF8000 werden von uns NIE
 * beschrieben", fw/main.c 5394; echter OEM-WDT = 0xFFFFFD40 und dessen
 * Pet "geht auf dieser MC-Klasse ins Leere, dabt=0 bewiesen").
 * Unser hal_wdt_disarm/arm_kick schrieb ST_CR/ST_PIMR = 0x2340/0x3700 und
 * hal_wdt_kick ST_CR = 0xC071 JE LOOP-ITERATION — der maßgebliche
 * Wedge-Verdacht. Default (CANCASE_WDT_TOUCH=0): gar kein Zugriff mehr. */
#ifndef CANCASE_WDT_TOUCH
#define CANCASE_WDT_TOUCH 0
#endif
void hal_wdt_read_state(uint16_t *omr, uint16_t *cmr, uint16_t *cr) {
#if CANCASE_WDT_TOUCH
    if (omr) *omr = *(volatile uint16_t *)WD_OMR;
    if (cmr) *cmr = *(volatile uint16_t *)WD_CMR;
    if (cr)  *cr  = *(volatile uint16_t *)WD_CR;
#else
    if (omr) *omr = 0;
    if (cmr) *cmr = 0;
    if (cr) *cr = 0;
#endif
}
void hal_wdt_disarm(void) {
#if CANCASE_WDT_TOUCH
    *(volatile uint16_t *)WD_OMR = WD_OMR_DISARM;
#endif
}
void hal_wdt_arm_kick(void) {
#if CANCASE_WDT_TOUCH
    *(volatile uint16_t *)WD_OMR = WD_OMR_DISARM;   /* OEM sequence */
    *(volatile uint16_t *)WD_CMR = WD_CMR_OEM;
    *(volatile uint16_t *)WD_CR  = WD_KEY_RESTART;
    *(volatile uint16_t *)WD_OMR = WD_OMR_ARM_RSTEN;
#endif
}
void hal_wdt_kick(void) {
#if CANCASE_WDT_TOUCH
    *(volatile uint16_t *)WD_CR = WD_KEY_RESTART;
#endif
}

/* ---- e6 transceiver lid (RMW only; the bit flickers, never poll it) ---- */
void hal_transceiver_enable(unsigned ch) {
    uint16_t v = *eng16(ENGINE_E6);
    v |= (uint16_t)(0x10u << ch);
    *eng16(ENGINE_E6) = v;
}
void hal_transceiver_disable(unsigned ch) {
    uint16_t v = *eng16(ENGINE_E6);
    v &= (uint16_t)~(0x10u << ch);
    *eng16(ENGINE_E6) = v;
}

/* ---- doorbells / masks / warm values (proven chain, stage 29 mirror) ---- */
hal_status_t hal_doorbell_channel(unsigned ch) {
    /* channel doorbell: RMW like the OEM (bits 0x100<<ch), 0x33E mask */
    uint16_t db = *eng16(ENGINE_E0);
    db = (uint16_t)((db & 0x33Eu) | (0x100u << ch));
    *eng16(ENGINE_E0) = db;
    hal_busy_wait_ms(1);
    return HAL_OK;
}

hal_status_t hal_engine_channel_flow(unsigned ch) {
    /* 0x2596c mirror (proven "bare" variant): e6 bic 0x10, 1 ms,
     * GCH(0)+0x00 = 0, GCH+0x0C enable bits (ch0: 0x0001, ch1: 0x0010).
     * Der ch0-Zweig bleibt die bewährte Originalsequenz. */
    if (ch == 0) {
        { uint16_t v = *eng16(ENGINE_E6); v &= (uint16_t)~0x10u;
          *eng16(ENGINE_E6) = v; }
        hal_busy_wait_ms(1);
        *eng16(GCH(0) + 0x00) = 0;
        hal_busy_wait_ms(1);
        *eng16(GCH_CH_EN(0)) |= 0x0001u;
        *eng16(GCH_CH_EN(1)) |= 0x0010u;
        return HAL_OK;
    }
    if (ch != 1)
        return HAL_BAD_STATE;

    /* INTERPRETATION: ch1-Analogie zu ch0, hardware-zu-verifizieren.
     * Nur die ch1-Bank und ihr belegtes Enable-Bit 0x0010 verwenden;
     * die ch0-Bank wird in diesem Zweig nicht neu initialisiert. */
    { uint16_t v = *eng16(ENGINE_E6); v &= (uint16_t)~0x20u;
      *eng16(ENGINE_E6) = v; }
    hal_busy_wait_ms(1);
    *eng16(GCH(1) + 0x00) = 0;
    hal_busy_wait_ms(1);
    *eng16(GCH_CH_EN(1)) |= 0x0010u;
    return HAL_OK;
}

hal_status_t hal_engine_doorbell_dances(void) {
    /* proven bring-up sequence (0x2899c mirror): |=0x300, 50 ms,
     * |=0x000e, 10 ms, |=0x0080 */
    *eng16(ENGINE_E0) |= 0x0300u;
    hal_busy_wait_ms(50);
    *eng16(ENGINE_E0) |= 0x000eu;
    hal_busy_wait_ms(10);
    *eng16(ENGINE_E0) |= 0x0080u;
    return HAL_OK;
}

hal_status_t hal_engine_dir_masks(unsigned ch, bool preserve_other) {
    if (ch == 0) {
        /* Bewährte ch0-Werte und Schreibreihenfolge unveraendert. Ist CH1
         * aktiv, darf dessen TX-Direction nicht durch eine CH0-Reinit
         * geloescht werden; der CH0-Start mit CH1 OFF bleibt exakt gleich. */
        *eng16(GCH(0) + 0x00) = 0x000f;   /* TX direction -> ch0 */
        if (!preserve_other)
            *eng16(GCH(1) + 0x00) = 0x0000;
        *eng16(GCH(0) + 0x06) = 0x0004;  /* 0x2d774 tail: BEFORE SJA start */
        return HAL_OK;
    }
    if (ch != 1)
        return HAL_BAD_STATE;

    /* INTERPRETATION: ch1-Analogie zu ch0, hardware-zu-verifizieren.
     * TX-Direction 0x000f und Strobe 0x0004 auf der ch1-Bank; ch0 wird
     * hier nicht ueberschrieben. */
    *eng16(GCH(1) + 0x00) = 0x000f;
    *eng16(GCH(1) + 0x06) = 0x0004;
    return HAL_OK;
}

hal_status_t hal_engine_warm_values(unsigned ch, bool preserve_other) {
    /* stage-8 mirror: the values the engine materializes in warm state */
    if (ch == 0) {
        /* Bewährte ch0-Werte und Reihenfolge. Bei aktivem CH1 werden nur
         * die Schreibzugriffe auf dessen Bank ausgelassen, damit eine
         * CH0-Reinit nicht CH1s Direction/Warmwerte ueberschreibt. */
        if (!preserve_other)
            *eng16(GCH(1) + 0x00) = 0x000Eu;
        *eng16(GCH(0) + 0x02) = 0x0011u;
        if (!preserve_other)
            *eng16(GCH(1) + 0x02) = 0x0011u;
        { uint16_t fv = *eng16(FPGA_WINDOW);
          *eng16(FPGA_WINDOW) = (uint16_t)(fv | 0x10u); }
        *eng16(GCH(0) + 0x02) = 0x0011u; /* LAST step before first TX (v0.83) */
        return HAL_OK;
    }
    if (ch != 1)
        return HAL_BAD_STATE;

    /* INTERPRETATION: ch1-Analogie zu ch0, hardware-zu-verifizieren.
     * 0x000e an GCH(1)+0x00 ist bereits im HAL-Spiegel belegt; die
     * ausgewählten +0x02-Schreibzugriffe und ihre Reihenfolge sind die
     * ch1-Analogie. Der FPGA-Schritt ist gemeinsam und bleibt gleich. */
    *eng16(GCH(1) + 0x00) = 0x000Eu;
    *eng16(GCH(1) + 0x02) = 0x0011u;
    { uint16_t fv = *eng16(FPGA_WINDOW);
      *eng16(FPGA_WINDOW) = (uint16_t)(fv | 0x10u); }
    *eng16(GCH(1) + 0x02) = 0x0011u;
    return HAL_OK;
}

hal_status_t hal_e0_cleanup(void) {
    *eng16(ENGINE_E0) = (uint16_t)(*eng16(ENGINE_E0) & (uint16_t)~0x400u);
    return HAL_OK;
}

hal_status_t hal_pio_can_pins(unsigned ch) {
    /* plain write (proven): PDR = 0x200 (ch0) / 0x400 (ch1) */
    *(volatile uint32_t *)PIO_PDR = (ch == 0) ? 0x200u : 0x400u;
    return HAL_OK;
}

hal_status_t hal_aic_sja_clear(unsigned ch) {
    /* 0x2d284 mirror: ICCR with the channel SJA IRQ id; PROVEN address
     * 0xFFFFF128 (the +0x28 variant of the first skeleton was wrong). */
    *(volatile uint32_t *)AIC_ICCR = (ch == 0) ? 0x00010000u : 0x00020000u;
    return HAL_OK;
}

/* ---- detect + harvest (the chain that OPENS the SJA window) ------------- */
static uint32_t popcount16(uint16_t w) {
    uint32_t p = 0;
    while (w) { p += (w & 1u); w >>= 1; }
    return p;
}

static void csa_apply_word(unsigned n, uint16_t w) {
    uint32_t bits = (uint32_t)(((w & 0x70u) << 5) | ((w & 0x0Fu) << 2));
    uint32_t csa = *(volatile uint32_t *)EBI_CSA(n);
    csa = (csa & 0xFFFFF1C3u) | bits;
    *(volatile uint32_t *)EBI_CSA(n) = csa;
}

static void harvest_words(uint16_t w[3]) {
    w[0] = *eng16(ENGINE_E20);
    w[1] = *eng16(ENGINE_E22);
    w[2] = *eng16(ENGINE_E24);
}

static uint8_t harvest_ip(const uint16_t w[3]) {
    uint32_t zeroes = (w[0] == 0) + (w[1] == 0) + (w[2] == 0);
    uint32_t pc = popcount16(w[0]) | popcount16(w[1]) | popcount16(w[2]);
    return (uint8_t)(((zeroes != 0u) || (pc & 1u)) ? 1u : 0u);
}

static hal_status_t engine_restore_channel(unsigned ch) {
    volatile uint8_t *win =
        (volatile uint8_t *)(uintptr_t)(SJA_BASE(ch));
    unsigned k;
    /* e6 pulse: |= (1<<ch), ~100 us, &= ~(1<<ch) */
    *eng16(ENGINE_E6) = (uint16_t)(*eng16(ENGINE_E6) | (1u << ch));
    hal_busy_wait_ms(0);              /* ~100 us: 1 loop of the calibrated spin */
    *eng16(ENGINE_E6) = (uint16_t)(*eng16(ENGINE_E6) & (uint16_t)~(1u << ch));
    /* RM entry: write MOD|=1 and poll until it sticks (10 x 1 ms) */
    for (k = 0; k < 10u; k++) {
        win[0x00] = (uint8_t)(win[0x00] | 0x01u);
        hal_busy_wait_ms(1);
        if (win[0x00] & 0x01u)
            break;
    }
    if (!(win[0x00] & 0x01u))
        return HAL_BAD_STATE;          /* err 0x61: window dead */
    win[0x1F] = (uint8_t)(win[0x1F] | 0x80u);   /* CDR |= 0x80 */
    if (win[0x03] != 0u)                /* win[3] must read 0 */
        return HAL_BAD_STATE;          /* err 0x60 */
    return HAL_OK;
}

/* ---- bring-up (proven stage-29 chain, see doc/FINDINGS.md §10) ---------- */
hal_status_t hal_init(hal_bootinfo_t *info) {
    unsigned i, iter;
    uint16_t w[3];
    uint8_t ip1;
    hal_bootinfo_t local;

    if (!info)
        info = &local;
    info->detect_ok = false;
    info->restore_err = 0xFF;

    hal_wdt_read_state(&info->wd_omr_boot, &info->wd_cmr_boot,
                       &info->wd_cr_boot);
    info->watchdog_was_armed = (info->wd_omr_boot & 0x0003) != 0;
    info->ltick_hz = 1330;   /* measured; recalibrate per run */

    /* 1 INIT (PLAIN writes! RMW on PER/OER would flood pins to GPIO) */
    *(volatile uint32_t *)0xFFFF0000UL = 0x180u;   /* PER  = PA7/PA8      */
    *(volatile uint32_t *)0xFFFF0010UL = 0x180u;   /* OER  = output       */
    *(volatile uint32_t *)0xFFFF0030UL = 0x180u;   /* SODR = high         */
    hal_busy_wait_ms(1);

    /* 2 e66 pulse (piggy reset semantics, 0x2b5f0) */
    *eng16(ENGINE_E66) = (uint16_t)(*eng16(ENGINE_E66) | 0x000Fu);
    hal_busy_wait_ms(4);
    *eng16(ENGINE_E66) = (uint16_t)(*eng16(ENGINE_E66) & 0xFFF0u);

    /* 3 KICK + detect doorbell */
    *eng16(ENGINE_E6) = 0x000Fu;
    *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu) | 0x400u);

    /* 4 POLL: (e26 & 7) == 4 && e4 >= 0x2E, 200 x 10 ms, re-kick @100 ms */
    for (iter = 0; iter < 200u; iter++) {
        uint16_t e26 = *eng16(ENGINE_E26);
        uint16_t e4 = *eng16(ENGINE_E4);
        if ((e26 & 7u) == 4u && e4 >= 0x2Eu)
            break;
        if (iter != 0 && (iter % 10u) == 0u) {
            *eng16(ENGINE_E6) = 0x000Fu;              /* re-kick, idempotent */
            *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu)
                                           | 0x400u);
        }
        hal_busy_wait_ms(10);
    }
    if (iter >= 200u)
        return HAL_TIMEOUT;            /* engine never confirmed detect */

    /* 5 HARVEST -> EBI CSA writeback (data path) */
    harvest_words(w);
    for (i = 0; i < 3u; i++)
        csa_apply_word(i, w[i]);
    ip1 = harvest_ip(w);
    if (ip1)
        *(volatile uint32_t *)EBI_CSA(0) |= 0x630u;   /* safety: CSA1      */
    /* ONE safety call (0x2bd00 style): CSA2/CSA3 |= 0x63C, always */
    *(volatile uint32_t *)EBI_CSA(1) |= 0x63Cu;
    *(volatile uint32_t *)EBI_CSA(2) |= 0x63Cu;

    /* 6 re-kick + second harvest (matrix moved on) */
    hal_busy_wait_ms(200);
    *eng16(ENGINE_E6) = 0x000Fu;
    *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu) | 0x400u);
    hal_busy_wait_ms(10);
    harvest_words(w);
    if (harvest_ip(w))
        *(volatile uint32_t *)EBI_CSA(0) |= 0x630u;

    for (i = 0; i < 3u; i++)
        info->csa[i] = *(volatile uint32_t *)EBI_CSA(i);
    info->harvest_w[0] = w[0]; info->harvest_w[1] = w[1];
    info->harvest_w[2] = w[2];
    info->detect_ok = true;

    /* 7 RESTORE both channels (opens the windows) */
    info->restore_err = 0;
    for (i = 0; i < 2u; i++) {
        hal_status_t st = engine_restore_channel(i);
        if (st != HAL_OK) {
            info->restore_err = (st == HAL_TIMEOUT) ? 0x61u : 0x60u;
            return st;
        }
    }
    return HAL_OK;
}

/* v1.08b: kumulative hal_init-Präfixe für die Host-Bisektion (op 0x40).
 * Jeder Schritt = genau EIN neuer Block gegenüber dem letzten grünen
 * Lauf; der Host fährt H0 (noop) → H10 und sichert nach jedem Schritt
 * 0x33/0x52. Die Steps sind NICHT kumulativ im Aufruf — jeder Lauf
 * startet vom sauberen Replug/Bootcode-Zustand und führt die Präfixe
 * 1..step der Reihe nach aus. */
hal_status_t hal_init_step(unsigned step)
{
    uint16_t w[3];
    uint8_t ip1;
    unsigned i, iter;

    switch (step) {
    case 0:                                  /* H0: no-op transport check */
        return HAL_OK;
    case 1:                                  /* H1: PIO PER/OER/SODR      */
        *(volatile uint32_t *)0xFFFF0000UL = 0x180u;
        *(volatile uint32_t *)0xFFFF0010UL = 0x180u;
        *(volatile uint32_t *)0xFFFF0030UL = 0x180u;
        hal_busy_wait_ms(1);
        return HAL_OK;
    case 2:                                  /* H2: e66 pulse             */
        *eng16(ENGINE_E66) = (uint16_t)(*eng16(ENGINE_E66) | 0x000Fu);
        hal_busy_wait_ms(4);
        *eng16(ENGINE_E66) = (uint16_t)(*eng16(ENGINE_E66) & 0xFFF0u);
        return HAL_OK;
    case 3:                                  /* H3: E6-Kick + E0-Doorbell */
        *eng16(ENGINE_E6) = 0x000Fu;
        *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu) | 0x400u);
        return HAL_OK;
    case 4:                                  /* H4: detect poll 200x10ms  */
        for (iter = 0; iter < 200u; iter++) {
            uint16_t e26 = *eng16(ENGINE_E26);
            uint16_t e4 = *eng16(ENGINE_E4);
            if ((e26 & 7u) == 4u && e4 >= 0x2Eu) break;
            if (iter != 0 && (iter % 10u) == 0u) {
                *eng16(ENGINE_E6) = 0x000Fu;
                *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu) | 0x400u);
            }
            hal_busy_wait_ms(10);
        }
        return (iter >= 200u) ? HAL_TIMEOUT : HAL_OK;
    case 5:                                  /* H5: harvest + CSA writeback */
        harvest_words(w);
        for (i = 0; i < 3u; i++) csa_apply_word(i, w[i]);
        ip1 = harvest_ip(w);
        if (ip1) *(volatile uint32_t *)EBI_CSA(0) |= 0x630u;
        *(volatile uint32_t *)EBI_CSA(1) |= 0x63Cu;
        *(volatile uint32_t *)EBI_CSA(2) |= 0x63Cu;
        return HAL_OK;
    case 6:                                  /* H6: re-kick + 2nd harvest */
        hal_busy_wait_ms(200);
        *eng16(ENGINE_E6) = 0x000Fu;
        *eng16(ENGINE_E0) = (uint16_t)((*eng16(ENGINE_E0) & 0x33Eu) | 0x400u);
        hal_busy_wait_ms(10);
        harvest_words(w);
        if (harvest_ip(w)) *(volatile uint32_t *)EBI_CSA(0) |= 0x630u;
        return HAL_OK;
    case 7:                                  /* H7: restore ch0 */
        return engine_restore_channel(0);
    case 8:                                  /* H8: restore ch1 */
        return engine_restore_channel(1);
    case 9:                                  /* SJA full init (no engine) */
        {
            can_config_t cfg = { .bitrate = 500000,
                                 .acceptance_mask = 0xFFFFFFFF };
            return sja_full_init(CAN_CH0, &cfg) ? HAL_BAD_STATE : HAL_OK;
        }
    default:
        return HAL_BAD_STATE;
    }
}
static volatile uint32_t s_ltick;

uint32_t hal_ltick(void)            { return s_ltick; }
uint32_t hal_ltick_from(uint32_t t) { return s_ltick - t; }
void hal_ltick_step(void)
{
    s_ltick++;
    /* LED-only clock: fractional 1000/1330 ms per loop pass. Event sites
     * read hal_led_ms_now directly, so their timestamp needs no function call. */
    s_led_fraction = hal_led_fraction_step(s_led_fraction, &hal_led_ms_now);
}
void hal_ltick_calibrate(void)      { /* TODO: host-raster tie-in */ }

/* Busy waits add their measured milliseconds directly to the same LED-only
 * clock. Protocol/frame ltick remains unchanged. */
uint32_t hal_led_millis(void)       { return hal_led_ms_now; }

/* ---- heartbeat (PIO toggle + counter; the PA14 lesson lives here:
 *      ONLY touch pins whose OEM role we have verified. PA14 handling is
 *      what caused the historical idle-death; keep pins minimal.) -------- */
void hal_heartbeat_init(void) {}
void hal_heartbeat_tick(void)  { s_ltick++; }
uint32_t hal_heartbeat_count(void) { return s_ltick; }

/* ---- piggy detect (transceiver type only; SPI dialog stub) -------------- */
piggy_type_t hal_piggy_detect(unsigned ch) {
    /* TODO: 0xFFFD0000 dialog; OEM checks [r6]==7 / 0x87.
     * ch1 ships an opto low-speed piggy (not couplable to HS). */
    (void)ch;
    return PIGGY_UNKNOWN;
}
