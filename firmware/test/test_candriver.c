/* Host-side unit tests for the pure candriver functions (no hardware). */
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include "cancase/candriver.h"
#include "cancase/led.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#ifdef HOST_TESTS
enum { TEST_SJA_MOD = 0x00, TEST_SJA_CMR = 0x01, TEST_SJA_SR = 0x02,
       TEST_SJA_IR = 0x03, TEST_SJA_IER = 0x04, TEST_SJA_BTR1 = 0x07,
       TEST_SJA_ALC = 0x0B, TEST_SJA_ECC = 0x0C, TEST_SJA_RXERR = 0x0E,
       TEST_SJA_TXERR = 0x0F, TEST_SJA_WIN = 0x10, TEST_SJA_CDR = 0x1F };

static void test_error_decode(void)
{
    can_status_t s;
    unsigned before;

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);

    /* Alle Fehlerbits gleichzeitig: DOI/EPI/BEI/ALI/EWI nach AN97076. */
    host_sja_regs[0][TEST_SJA_ALC] = 0x2A;
    host_sja_regs[0][TEST_SJA_ECC] = 0x35; /* RX, Code 1, Position 5 */
    host_sja_regs[0][TEST_SJA_IR] = 0xF4;
    host_sja_regs[0][TEST_SJA_SR] = 0x04;
    host_sja_regs[0][TEST_SJA_TXERR] = 96;
    host_sja_regs[0][TEST_SJA_RXERR] = 127;
    can_get_status(CAN_CH0, &s);

    CHECK(s.ir == 0xF4);
    CHECK(s.bus_error_count == 1);       /* BEI = 0x20 */
    CHECK(s.arb_lost_count == 1);        /* ALI = 0x40 */
    CHECK(s.overrun_count == 1);         /* DOI = 0x04 */
    CHECK(s.err_passive_count == 1);     /* EPI = 0x10 */
    CHECK(s.err_warning_count == 1);     /* EWI = 0x80 */
    CHECK(s.last_ecc == 0x35 && s.last_alc == 0x2A);
    CHECK(s.txerr == 96 && s.rxerr == 127);
    CHECK(host_sja_regs[0][TEST_SJA_IR] == 0); /* clear-on-read */
    CHECK(host_sja_read_count >= 3);
    CHECK(host_sja_read_log[0] == TEST_SJA_ALC);
    CHECK(host_sja_read_log[1] == TEST_SJA_ECC);
    CHECK(host_sja_read_log[2] == TEST_SJA_IR);

    /* Ohne neue IR-Flags bleiben Zaehler und Fehler-Snapshots erhalten. */
    host_sja_regs[0][TEST_SJA_ALC] = 0x11;
    host_sja_regs[0][TEST_SJA_ECC] = 0x22;
    before = host_sja_read_count;
    can_get_status(CAN_CH0, &s);
    CHECK(s.bus_error_count == 1 && s.arb_lost_count == 1);
    CHECK(s.overrun_count == 1 && s.err_passive_count == 1);
    CHECK(s.err_warning_count == 1);
    CHECK(s.last_ecc == 0x35 && s.last_alc == 0x2A);
    CHECK(host_sja_read_log[before] == TEST_SJA_ALC);
    CHECK(host_sja_read_log[before + 1] == TEST_SJA_ECC);
    CHECK(host_sja_read_log[before + 2] == TEST_SJA_IR);

    /* RAM-Status liefert dieselben Zaehler, liest aber kein Register. */
    before = host_sja_read_count;
    can_get_status_ram(CAN_CH0, &s);
    CHECK(host_sja_read_count == before);
    CHECK(s.bus_error_count == 1 && s.last_ecc == 0x35);
    CHECK(s.last_alc == 0x2A && s.err_warning_count == 1);

    /* Ein erneutes BEI-Ereignis zaehlt genau einmal und aktualisiert ECC/ALC. */
    host_sja_regs[0][TEST_SJA_IR] = 0x20;
    host_sja_regs[0][TEST_SJA_ALC] = 0x07;
    host_sja_regs[0][TEST_SJA_ECC] = 0x46;
    can_get_status(CAN_CH0, &s);
    CHECK(s.bus_error_count == 2 && s.arb_lost_count == 1);
    CHECK(s.last_ecc == 0x46 && s.last_alc == 0x07);
}

static void test_error_decode_individual_bits(void)
{
    static const uint8_t bits[] = { 0x04, 0x10, 0x20, 0x40, 0x80 };

    for (unsigned i = 0; i < sizeof bits; i++) {
        can_status_t s;

        can_test_reset();
        host_sja_mock_reset();
        can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
        host_sja_regs[0][TEST_SJA_IR] = bits[i];
        host_sja_regs[0][TEST_SJA_ALC] = 0x12;
        host_sja_regs[0][TEST_SJA_ECC] = 0x34;
        can_get_status(CAN_CH0, &s);
        CHECK(s.overrun_count == (i == 0));       /* DOI 0x04 */
        CHECK(s.err_passive_count == (i == 1));   /* EPI 0x10 */
        CHECK(s.bus_error_count == (i == 2));     /* BEI 0x20 */
        CHECK(s.arb_lost_count == (i == 3));      /* ALI 0x40 */
        CHECK(s.err_warning_count == (i == 4));   /* EWI 0x80 */
        CHECK(s.last_ecc == 0x34 && s.last_alc == 0x12);
    }
}

static void test_ctrlmode(void)
{
    can_config_t cfg = {0};
    can_frame_t frame = { .id = 0x123, .dlc = 0 };

    /* Loopback: STM wird vor dem RM-Leave gesetzt. */
    host_sja_mock_reset();
    cfg.bitrate = 500000;
    cfg.loopback = true;
    CHECK(sja_full_init(CAN_CH0, &cfg) == 0);
    CHECK((host_sja_regs[0][TEST_SJA_MOD] & 0x04u) != 0);

    /* SAM bei 500 kbit/s: BTR1.Bit7 wird gesetzt. */
    host_sja_mock_reset();
    cfg = (can_config_t){ .bitrate = 500000, .triple_sampling = true };
    CHECK(sja_full_init(CAN_CH0, &cfg) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_BTR1] == 0x9C);

    /* SAM-Gate bei 1 Mbit/s: kein zusaetzliches Bit7. */
    host_sja_mock_reset();
    cfg = (can_config_t){ .bitrate = 1000000, .triple_sampling = true };
    CHECK(sja_full_init(CAN_CH0, &cfg) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_BTR1] == 0x14);
    CHECK((host_sja_regs[0][TEST_SJA_BTR1] & 0x80u) == 0);

    /* Ohne Triple-Sampling bleibt der bewährte 500k-BTR1-Wert.
     * Derselbe RM-Init muss TEC und REC definiert auf 0 setzen. */
    host_sja_mock_reset();
    host_sja_regs[0][TEST_SJA_TXERR] = 0x60;
    host_sja_regs[0][TEST_SJA_RXERR] = 0x81;
    cfg = (can_config_t){ .bitrate = 500000 };
    CHECK(sja_full_init(CAN_CH0, &cfg) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_BTR1] == 0x1C);
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 0);
    CHECK(host_sja_regs[0][TEST_SJA_RXERR] == 0);

    /* Loopback-TX verwendet SRR statt TR; Normal-TX bleibt TR. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    can_test_set_loopback(CAN_CH0, true);
    host_sja_regs[0][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[0][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH0, &frame) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x10);

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    can_test_set_loopback(CAN_CH0, false);
    host_sja_regs[0][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[0][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH0, &frame) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x01);
}

static unsigned mock_write_count;
static unsigned mock_non_mod_write_count;

static void host_reject_rm(unsigned ch, unsigned reg, uint8_t value)
{
    mock_write_count++;
    if (reg != TEST_SJA_MOD) mock_non_mod_write_count++;
    if (reg == TEST_SJA_MOD && (value & 0x01u))
        host_sja_regs[ch][TEST_SJA_MOD] = value & (uint8_t)~0x01u;
}

static void test_clear_error_counters(void)
{
    can_status_t status;

    /* Erfolg: beide Zaehler auf 0, RM verlassen und RAM-Fehlerstand aktiv. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_TXERR] = 0x60;
    host_sja_regs[0][TEST_SJA_RXERR] = 0x81;
    CHECK(can_clear_error_counters(CAN_CH0) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 0);
    CHECK(host_sja_regs[0][TEST_SJA_RXERR] == 0);
    CHECK((host_sja_regs[0][TEST_SJA_MOD] & 0x01u) == 0);
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.err == CAN_ERR_ACTIVE);

    /* RM-Readback verweigert: zehn MOD-Versuche, aber kein anderer Write. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_TXERR] = 0x60;
    host_sja_regs[0][TEST_SJA_RXERR] = 0x81;
    mock_write_count = 0;
    mock_non_mod_write_count = 0;
    host_sja_write_hook = host_reject_rm;
    CHECK(can_clear_error_counters(CAN_CH0) == -1);
    CHECK(mock_write_count == 10);
    CHECK(mock_non_mod_write_count == 0);
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 0x60);
    CHECK(host_sja_regs[0][TEST_SJA_RXERR] == 0x81);

    /* OFF-Gate: weder Register-Reads noch Writes. */
    can_test_reset();
    host_sja_mock_reset();
    mock_write_count = 0;
    mock_non_mod_write_count = 0;
    host_sja_write_hook = host_reject_rm;
    CHECK(can_clear_error_counters(CAN_CH0) == -1);
    CHECK(host_sja_read_count == 0);
    CHECK(mock_write_count == 0);
}

static void check_ier_aic_cleanup(void);

static unsigned mock_counter_writes;
static unsigned mock_counter_fail_writes;
static unsigned mock_counter_reads;
static unsigned mock_counter_read_mask;

static void host_counter_read_count(unsigned ch, unsigned reg)
{
    (void)ch;
    if (reg == TEST_SJA_TXERR || reg == TEST_SJA_RXERR) {
        mock_counter_reads++;
        mock_counter_read_mask |= reg == TEST_SJA_TXERR ? 1u : 2u;
    }
}

static void host_counter_readback_fail(unsigned ch, unsigned reg, uint8_t value)
{
    if ((reg == TEST_SJA_TXERR || reg == TEST_SJA_RXERR) && value == 0u) {
        mock_counter_writes++;
        if (mock_counter_writes <= mock_counter_fail_writes)
            host_sja_regs[ch][reg] = 0x81u;
    }
}

static void test_init_counter_readback(void)
{
    can_config_t cfg = { .bitrate = 500000 };
    can_status_t status;

    /* Erster Readback scheitert fuer beide Zaehler, der eine RM-Retry
     * healiert sie. IER enthaelt seit v0.12 kein EIE mehr. */
    can_test_reset();
    host_sja_mock_reset();
    host_sja_regs[0][TEST_SJA_TXERR] = 0x60;
    host_sja_regs[0][TEST_SJA_RXERR] = 0x81;
    mock_counter_writes = 0;
    mock_counter_fail_writes = 2;
    mock_counter_reads = 0;
    mock_counter_read_mask = 0;
    host_sja_write_hook = host_counter_readback_fail;
    host_sja_read_hook = host_counter_read_count;
    CHECK(sja_full_init(CAN_CH0, &cfg) == 0);
    CHECK(mock_counter_writes == 4);
    CHECK(mock_counter_reads == 4 && mock_counter_read_mask == 3u);
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 0);
    CHECK(host_sja_regs[0][TEST_SJA_RXERR] == 0);
    CHECK(host_sja_regs[0][TEST_SJA_IER] == 0xA3);
    CHECK((host_sja_regs[0][TEST_SJA_IER] & 0x04u) == 0);
    CHECK((host_sja_regs[0][TEST_SJA_MOD] & 0x01u) == 0);

    /* Auch der Retry scheitert: genau vier Counter-Writes, dann Init-Fail
     * ueber den bestehenden IER/AIC-Sicherheitspfad. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    mock_counter_writes = 0;
    mock_counter_fail_writes = 4;
    mock_counter_reads = 0;
    mock_counter_read_mask = 0;
    host_sja_write_hook = host_counter_readback_fail;
    host_sja_read_hook = host_counter_read_count;
    CHECK(sja_full_init(CAN_CH0, &cfg) == -1);
    CHECK(mock_counter_writes == 4);
    CHECK(mock_counter_reads == 4 && mock_counter_read_mask == 3u);
    check_ier_aic_cleanup();
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_STOPPED);
}

static uint32_t sja_event_value(unsigned ch, unsigned reg, uint8_t value)
{
    return ((uint32_t)ch << 24) | ((uint32_t)reg << 8) | value;
}

static void host_fail_cdr(unsigned ch, unsigned reg, uint8_t value)
{
    if (reg == TEST_SJA_CDR)
        host_sja_regs[ch][reg] = value & (uint8_t)~0x80u;
}

static void host_fail_rm_leave(unsigned ch, unsigned reg, uint8_t value)
{
    if (reg == TEST_SJA_MOD && !(value & 0x01u))
        host_sja_regs[ch][reg] = value | 0x01u;
}

static void check_ier_aic_cleanup(void)
{
    int ier_index = -1, aic_index = -1;
    unsigned count = host_hal_event_count;

    if (count > HOST_HAL_EVENT_LOG_MAX) count = HOST_HAL_EVENT_LOG_MAX;
    for (unsigned i = 0; i < count; i++) {
        if (host_hal_event_types[i] == HOST_HAL_EV_SJA_WRITE &&
            (host_hal_event_values[i] & 0xFFFFu) ==
                ((TEST_SJA_IER << 8) | 0u))
            ier_index = (int)i;
        if (host_hal_event_types[i] == HOST_HAL_EV_AIC_CLEAR)
            aic_index = (int)i;
    }
    CHECK(ier_index >= 0);
    CHECK(aic_index > ier_index);
    CHECK(host_sja_regs[0][TEST_SJA_IER] == 0);
}

static void test_reinit_wedge(void)
{
    can_config_t cfg = { .bitrate = 500000 };
    can_status_t status;

    /* Re-Init auf OPERATIONAL: erst CMR_AT, dann Disable, dann 50 ms. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    CHECK(can_init_channel(CAN_CH0, &cfg) == 0);
    CHECK(host_hal_event_count >= 3u);
    if (host_hal_event_count >= 3u) {
        CHECK(host_hal_event_types[0] == HOST_HAL_EV_SJA_WRITE);
        CHECK(host_hal_event_values[0] ==
              sja_event_value(CAN_CH0, TEST_SJA_CMR, 0x02));
        CHECK(host_hal_event_types[1] == HOST_HAL_EV_XCVR_DISABLE);
        CHECK(host_hal_event_types[2] == HOST_HAL_EV_WAIT_MS);
        CHECK(host_hal_event_values[2] == 50u);
    }

    /* CDR-Gate: IER=0 und AIC-Clear vor STOPPED. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_write_hook = host_fail_cdr;
    CHECK(sja_full_init(CAN_CH0, &cfg) == -1);
    check_ier_aic_cleanup();
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_STOPPED);

    /* RM-Leave-Gate: gleicher sicherer Rueckweg. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_write_hook = host_fail_rm_leave;
    CHECK(sja_full_init(CAN_CH0, &cfg) == -1);
    check_ier_aic_cleanup();
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_STOPPED);

    /* Erstinitialisierung OFF: kein Teardown-CMR_AT, Erfolg wie bisher. */
    can_test_reset();
    host_sja_mock_reset();
    CHECK(can_init_channel(CAN_CH0, &cfg) == 0);
    for (unsigned i = 0; i < host_hal_event_count &&
                         i < HOST_HAL_EVENT_LOG_MAX; i++) {
        CHECK(host_hal_event_types[i] != HOST_HAL_EV_XCVR_DISABLE);
        CHECK(!(host_hal_event_types[i] == HOST_HAL_EV_WAIT_MS &&
                host_hal_event_values[i] == 50u));
        CHECK(!(host_hal_event_types[i] == HOST_HAL_EV_SJA_WRITE &&
                host_hal_event_values[i] ==
                    sja_event_value(CAN_CH0, TEST_SJA_CMR, 0x02)));
    }
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_OPERATIONAL);
}

static void host_tx_bus_error(unsigned ch, unsigned reg, uint8_t value)
{
    if (reg == TEST_SJA_CMR && (value == 0x01u || value == 0x10u)) {
        host_sja_regs[ch][TEST_SJA_SR] |= 0x08u;   /* TCS */
        host_sja_regs[ch][TEST_SJA_IR] |= 0x20u;   /* BEI */
        host_sja_regs[ch][TEST_SJA_ECC] = 0xA5;
        host_sja_regs[ch][TEST_SJA_TXERR] += 8u;  /* echter HW-Zaehler */
    }
}

static unsigned mock_at_count;
static unsigned mock_heal_mode;
static unsigned mock_mod_writes;

static void host_tx_stall_heal(unsigned ch, unsigned reg, uint8_t value)
{
    if (reg == TEST_SJA_MOD) {
        mock_mod_writes++;
        if (mock_heal_mode == 5u && mock_mod_writes >= 2u) {
            /* RM-Eintritt dauerhaft verweigern, auch im Fail-Stop. */
            host_sja_regs[ch][TEST_SJA_MOD] = value & (uint8_t)~0x01u;
            return;
        }
        if (mock_heal_mode == 6u && mock_mod_writes == 3u) {
            /* Finales RM-Leave verweigern; der anschließende Fail-Stop-
             * Enter (Write 4) darf wieder gelingen. */
            host_sja_regs[ch][TEST_SJA_MOD] = value | 0x01u;
            return;
        }
        if (mock_heal_mode == 4u && mock_mod_writes == 3u) {
            /* Leave/Enter/Final-Leave: erst der operative RM-Austritt
             * gibt den vorher verriegelten Buffer frei. */
            host_sja_regs[ch][TEST_SJA_SR] = 0x0Cu;
            host_sja_regs[ch][TEST_SJA_IR] = 0x02u;
        }
        return;
    }
    if (reg == TEST_SJA_CMR && (value == 0x01u || value == 0x10u)) {
        if (mock_at_count == 0u) {
            /* Erster TR nach freiem TBS verriegelt in ES+TS. */
            host_sja_regs[ch][TEST_SJA_SR] = 0x60u;
            host_sja_regs[ch][TEST_SJA_IR] = 0;
        } else if (mock_heal_mode != 3u) {
            /* Nach erfolgreicher Heilung ist die naechste TX bestätigt. */
            host_sja_regs[ch][TEST_SJA_SR] = 0x0Cu;
            host_sja_regs[ch][TEST_SJA_IR] = 0x02u;
        }
        return;
    }
    if (reg != TEST_SJA_CMR || value != 0x02u) return;
    mock_at_count++;
    if (mock_heal_mode == 1u) {
        /* Direkter AT-Verify: Buffer sofort frei. */
        host_sja_regs[ch][TEST_SJA_SR] = 0x04u;
    } else if (mock_heal_mode == 2u && mock_at_count == 2u) {
        /* Erst der Teardown-AT gibt den Buffer frei und simuliert mit
         * TCS+TI zugleich die naechste erfolgreiche Kabel-an-Sendung. */
        host_sja_regs[ch][TEST_SJA_SR] = 0x0Cu;
        host_sja_regs[ch][TEST_SJA_IR] = 0x02u;
    }
    /* Modus 3 laesst SR=0x60 stehen: alle Verify-Polls scheitern.
     * Modus 4 heiliert erst im finalen RM-Leave (siehe MOD-Zweig). */
}

static unsigned host_event_type_count(unsigned type)
{
    unsigned n = 0;
    unsigned count = host_hal_event_count;

    if (count > HOST_HAL_EVENT_LOG_MAX) count = HOST_HAL_EVENT_LOG_MAX;
    for (unsigned i = 0; i < count; i++)
        if (host_hal_event_types[i] == type) n++;
    return n;
}

static unsigned mock_post_tec_reads;
static unsigned mock_post_rec_reads;
static unsigned mock_post_mod_writes;
static unsigned mock_post_fail_mode;

static void host_post_counter_read(unsigned ch, unsigned reg)
{
    /* Read 1 ist der RM-Readback, Read 2 der erste Post-Start-Live-Read.
     * Read 3 gehoert zum Retry-Clear, Read 4 zum finalen Live-Read. */
    if (reg == TEST_SJA_TXERR) {
        mock_post_tec_reads++;
        if ((mock_post_fail_mode == 1u && mock_post_tec_reads == 2u) ||
            (mock_post_fail_mode == 2u &&
             (mock_post_tec_reads == 2u || mock_post_tec_reads == 4u)))
            host_sja_regs[ch][TEST_SJA_TXERR] = 127u;
    } else if (reg == TEST_SJA_RXERR) {
        mock_post_rec_reads++;
        if (mock_post_fail_mode == 3u && mock_post_rec_reads == 2u)
            host_sja_regs[ch][TEST_SJA_RXERR] = 129u;
    }
}

static void host_post_mod_write(unsigned ch, unsigned reg, uint8_t value)
{
    (void)ch; (void)value;
    if (reg == TEST_SJA_MOD) mock_post_mod_writes++;
}

static void post_mock_reset(unsigned mode)
{
    can_test_reset();
    host_sja_mock_reset();
    mock_post_tec_reads = 0;
    mock_post_rec_reads = 0;
    mock_post_mod_writes = 0;
    mock_post_fail_mode = mode;
    host_sja_read_hook = host_post_counter_read;
    host_sja_write_hook = host_post_mod_write;
}

static void test_post_start_counter_verify(void)
{
    can_config_t cfg = { .bitrate = 500000 };
    can_status_t status;

    /* Normalfall: RM-Readback und Post-Start-Read sind beide null, kein
     * zusaetzlicher Retry (drei MOD-Writes gehoeren zur Full-Init). */
    post_mock_reset(0);
    CHECK(can_init_channel(CAN_CH0, &cfg) == 0);
    CHECK(mock_post_tec_reads == 2 && mock_post_rec_reads == 2);
    CHECK(mock_post_mod_writes == 3);

    /* TEC erscheint erst nach dem Engine-Start: genau ein Post-Retry
     * heiliert den operativen Zustand (drei zusaetzliche MOD-Writes). */
    post_mock_reset(1);
    CHECK(can_init_channel(CAN_CH0, &cfg) == 0);
    CHECK(mock_post_tec_reads == 4 && mock_post_rec_reads == 4);
    CHECK(mock_post_mod_writes == 6);
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 0);
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_OPERATIONAL);

    /* REC allein wird im selben Post-Pfad erkannt und geheilt. */
    post_mock_reset(3);
    CHECK(can_init_channel(CAN_CH0, &cfg) == 0);
    CHECK(mock_post_tec_reads == 4 && mock_post_rec_reads == 4);
    CHECK(mock_post_mod_writes == 6);
    CHECK(host_sja_regs[0][TEST_SJA_RXERR] == 0);

    /* Derselbe Heilfall muss auch im Bus-Off-Recovery-Pfad greifen. */
    post_mock_reset(1);
    CHECK(can_busoff_recovery(CAN_CH0) == 0);
    CHECK(mock_post_tec_reads == 4 && mock_post_mod_writes == 6);

    /* Auch Recovery propagiert den persistenten Post-Fehler unverändert. */
    post_mock_reset(2);
    CHECK(can_busoff_recovery(CAN_CH0) == CAN_INIT_ERR_COUNTER_VERIFY);

    /* Bleibt TEC auch nach dem einen Retry ungleich null, folgt der
     * eigene Fehler -2. Der Fehler-Stop erzwingt RM fuer STOPPED. */
    post_mock_reset(2);
    CHECK(can_init_channel(CAN_CH0, &cfg) == CAN_INIT_ERR_COUNTER_VERIFY);
    CHECK(mock_post_tec_reads == 4);
    CHECK(mock_post_mod_writes == 7); /* Init + Retry + Fail-Stop-RM */
    CHECK(host_sja_regs[0][TEST_SJA_TXERR] == 127u);
    CHECK((host_sja_regs[0][TEST_SJA_MOD] & 0x01u) != 0);
    check_ier_aic_cleanup();
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 1);
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_STOPPED);
}

static void test_tx_stall_self_heal(void)
{
    can_frame_t frame = { .id = 0x123, .dlc = 1, .data = { 0xAA } };
    can_status_t status;

    /* Direkter Verify nach AT: kein Transceiver-Teardown noetig. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS frei, TR erzeugt Stall */
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 1;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_at_count == 1);
    CHECK(mock_mod_writes == 0);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 0);
    CHECK((host_sja_regs[0][TEST_SJA_SR] & 0x04u) != 0);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);

    /* Eskalation: erster Verify scheitert, genau ein Teardown+Re-Enable,
     * zweiter Verify und die naechste TX laufen ohne down/up. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS frei, TR erzeugt Stall */
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 2;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_at_count == 2);
    CHECK(mock_mod_writes == 0);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 1);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_ENABLE) == 1);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);

    /* Dauerhaft verriegelt: nur ein Heal pro Aufruf, danach weiter -3;
     * die naechste TX sieht den weiterhin fehlenden TBS als -2. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS frei, TR erzeugt Stall */
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 3;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_at_count == 2);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 1);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_ENABLE) == 1);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_TBS_TIMEOUT);
    CHECK(mock_at_count == 2);
    CHECK(mock_mod_writes == 3); /* Leave + Enter + finales Leave */

    /* Option b: Erst nach dem erfolglosen Teardown-Verify kommt genau ein
     * RM-Toggle. Sein finaler RM-Austritt heilt hier den Buffer; die
     * naechste TX funktioniert ohne down/up. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04;
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 4;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_at_count == 2);
    CHECK(mock_mod_writes == 3);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 1);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_ENABLE) == 1);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
    CHECK(mock_mod_writes == 3); /* kein Heal-Loop bei der Folge-TX */

    /* RM-Eintritt verweigert: kein dritter Verify, Fail-Stop scheitert
     * ebenfalls am RM-Gate und faellt sicher auf OFF zurueck. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04;
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 5;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_mod_writes == 21); /* 1 Leave + 10 Enter + 10 Fail-Stop */
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_OFF);
    CHECK(host_sja_regs[0][TEST_SJA_IER] == 0);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_STATE);

    /* Finales RM-Leave verweigert: ebenfalls kein operativer Verify.
     * Der Fail-Stop-Enter gelingt und hinterlässt STOPPED mit RM. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04;
    mock_at_count = 0;
    mock_mod_writes = 0;
    mock_heal_mode = 6;
    host_sja_write_hook = host_tx_stall_heal;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(mock_mod_writes == 4); /* Leave+Enter+Leave+Fail-Stop */
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.state == CAN_ST_STOPPED);
    CHECK((host_sja_regs[0][TEST_SJA_MOD] & 0x01u) != 0);
    CHECK(host_sja_regs[0][TEST_SJA_IER] == 0);
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_STATE);
}

static unsigned mock_sr_reads;

static void host_delayed_tcs(unsigned ch, unsigned reg)
{
    if (reg != TEST_SJA_SR) return;
    mock_sr_reads++;
    /* Read 1 ist der initiale TBS-Poll, Read 11 der zehnte Completion-
     * Poll. Erst dort darf TCS erscheinen; der frische Sample sieht es
     * ebenfalls und darf keinen Heal mehr ausloesen. */
    if (mock_sr_reads == 11u)
        host_sja_regs[ch][TEST_SJA_SR] |= 0x08u;
}

static void test_tx_completion(void)
{
    can_frame_t frame = { .id = 0x123, .dlc = 1, .data = { 0xAA } };
    can_tx_trace_t trace;
    can_status_t status;

    /* Erfolg nur mit TCS+TI unterhalb des Error-Passive-Zustands. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[0][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.valid == 1 && trace.sequence == 1);
    CHECK(trace.rc == CAN_TX_OK && trace.ir == 0x02);
    CHECK((trace.sr & 0x08u) != 0 && trace.polls == 1);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x01); /* kein AT bei OK */

    /* REC>=128 vetoed eine bestaetigte TX nicht: rc bleibt OK, der
     * Fehlerstatus darf aus RXERR allein weiterhin PASSIVE melden. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x4C; /* TBS|TCS|ES, TS=0 */
    host_sja_regs[0][TEST_SJA_IR] = 0x02;
    host_sja_regs[0][TEST_SJA_RXERR] = 129;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.rc == CAN_TX_OK && trace.rxerr_after == 129);
    can_get_status_ram(CAN_CH0, &status);
    CHECK(status.err == CAN_ERR_PASSIVE);

    /* BEI nach CMR: ECC und TEC vorher/nachher stammen aus demselben
     * Completion-Sample; der Hook simuliert den Hardware-TEC-Sprung. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS, Hook setzt TCS */
    host_sja_regs[0][TEST_SJA_TXERR] = 3;
    host_sja_write_hook = host_tx_bus_error;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_BUS);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.valid == 1 && trace.rc == CAN_TX_ERR_BUS);
    CHECK(trace.ir == 0x20 && trace.ecc == 0xA5);
    CHECK(trace.tec_before == 3 && trace.tec_after == 11);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x01); /* kein AT bei BEI+TCS */
    can_get_status(CAN_CH0, &status);
    CHECK(status.bus_error_count == 1); /* kein Doppelzaehlen durch IR */

    /* BUS-Verdict ohne TCS nach zehn Polls: Die Sendung haengt noch im
     * Retry, daher muss genau dieser Fall die TXB mit CMR_AT freigeben. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS, TCS nie gesetzt */
    host_sja_regs[0][TEST_SJA_IR] = 0xA4; /* EWI | BEI | DOI */
    host_sja_regs[0][TEST_SJA_TXERR] = 128;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_BUS);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.rc == CAN_TX_ERR_BUS && trace.polls == 10);
    CHECK((trace.sr & 0x08u) == 0);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x02); /* AT bei BUS ohne TCS */

    /* TCS erst im zehnten Poll: BEI liefert weiter rc=-4, aber der frische
     * SR-Sample mit TCS sperrt AT und Eskalation verbindlich aus. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04;
    host_sja_regs[0][TEST_SJA_IR] = 0x20;
    mock_sr_reads = 0;
    host_sja_read_hook = host_delayed_tcs;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_BUS);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.rc == CAN_TX_ERR_BUS && trace.polls == 10);
    CHECK((trace.sr & 0x08u) != 0);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x01);
    CHECK(host_event_type_count(HOST_HAL_EV_XCVR_DISABLE) == 0);

    /* Ein parallel pending BEI vetoed ein bestaedigtes TCS+TI nicht; der
     * Fehler wird trotzdem als Bus-Error-Ereignis gezaehlt. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[0][TEST_SJA_IR] = 0x22; /* TI | BEI */
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
    can_get_status(CAN_CH0, &status);
    CHECK(status.bus_error_count == 1);

    /* TI ohne TCS ist laut AN97076 ein Abort, kein Completion-Timeout. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* TBS, TCS incomplete */
    host_sja_regs[0][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_NOT_CONFIRMED);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.rc == CAN_TX_ERR_NOT_CONFIRMED && trace.polls == 10);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x01); /* kein zusaetzlicher AT */

    /* Ohne TCS/BS läuft der Completion-Timeout nach zehn Polls ab. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x04; /* nur TBS */
    CHECK(can_send_frame(CAN_CH0, &frame) ==
          CAN_TX_ERR_COMPLETION_TIMEOUT);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.valid == 1 && trace.polls == 10);
    CHECK(trace.rc == CAN_TX_ERR_COMPLETION_TIMEOUT);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0x02); /* AT nach Timeout */

    /* BS hat Vorrang vor TI und wird auch im Status als BUSOFF gemeldet. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x8C; /* TBS | TCS | BS */
    host_sja_regs[0][TEST_SJA_IR] = 0x02;
    host_sja_regs[0][TEST_SJA_TXERR] = 127;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_BUSOFF);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.err == CAN_BUSOFF && trace.rc == CAN_TX_ERR_BUSOFF);
    can_get_status(CAN_CH0, &status);
    CHECK(status.err == CAN_BUSOFF);

    /* WARNING (96..127) ist weiterhin unterhalb PASSIVE; SR.ES allein
     * darf einen bestaetigten TX nicht verwerfen. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x4C; /* TBS | TCS | ES */
    host_sja_regs[0][TEST_SJA_IR] = 0x02;
    host_sja_regs[0][TEST_SJA_TXERR] = 96;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.err == CAN_ERR_ACTIVE);

    /* TCS+TI ab 128 (Error-Passive) ist projekt-bewiesen ein Abort. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x4C; /* TBS | TCS | ES */
    host_sja_regs[0][TEST_SJA_IR] = 0x02;
    host_sja_regs[0][TEST_SJA_TXERR] = 128;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_NOT_CONFIRMED);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.err == CAN_ERR_PASSIVE);

    /* Ein TBS-Timeout erfolgt vor CMR und erzeugt keinen TX-Trace. */
    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_TBS_TIMEOUT);
    can_get_tx_trace(CAN_CH0, &trace);
    CHECK(trace.valid == 0 && trace.sequence == 0);

    CHECK(can_error_state_from_counters(0, 128) == CAN_ERR_PASSIVE);
    CHECK(can_error_state_from_counters(127, 127) == CAN_ERR_ACTIVE);
}

static void test_ch1_path(void)
{
    can_frame_t frame = { .id = 0x321, .dlc = 1, .data = { 0x5A } };
    can_status_t status;
    can_config_t cfg = { .bitrate = 500000 };

    can_test_reset();
    host_sja_mock_reset();
    can_test_set_state(CAN_CH1, CAN_ST_OPERATIONAL);
    host_sja_regs[1][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[1][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH1, &frame) == 0);
    CHECK(host_sja_regs[1][TEST_SJA_CMR] == 0x01);
    CHECK(host_sja_regs[0][TEST_SJA_CMR] == 0);

    host_sja_regs[1][TEST_SJA_IR] = 0;
    can_get_status(CAN_CH1, &status);
    CHECK(status.tx_count == 1);
    CHECK(status.state == CAN_ST_OPERATIONAL);
    for (unsigned i = 0; i < host_sja_read_count; i++)
        CHECK((host_sja_read_log[i] >> 8) == CAN_CH1);

    /* Ungültige Kanäle werden vor SJA-/Engine-Zugriffen abgelehnt. */
    CHECK(can_init_channel((can_channel_t)2, &cfg) == -1);
}

static void led_fixture(void)
{
    can_test_reset();
    host_sja_mock_reset();
    led_test_reset();
}

static void led_mock_rx(void)
{
    can_frame_t frame;

    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x01; /* RBS */
    host_sja_regs[0][TEST_SJA_WIN] = 0x08;
    host_sja_regs[0][TEST_SJA_WIN + 1] = 0x20; /* std ID 0x100 */
    host_sja_regs[0][TEST_SJA_WIN + 2] = 0x00;
    CHECK(can_poll_frame(CAN_CH0, &frame));
}

static void led_mock_tx(void)
{
    can_frame_t frame = { .id = 0x123, .dlc = 1, .data = { 0x5A } };

    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x0C; /* TBS | TCS */
    host_sja_regs[0][TEST_SJA_IR] = 0x02; /* TI */
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_OK);
}

static void test_led_rmw_and_validation(void)
{
    uint16_t snapshot[HOST_ENGINE_WINDOW_WORDS];
    unsigned accesses;
    bool seen_ch0 = false, seen_ch1 = false;

    led_fixture();
    *eng16(LED_CH0_ADDR) = 0xA500u;
    *eng16(LED_CH1_ADDR) = 0x5A00u;
    *eng16(LED_CH0_ADDR - 2u) = 0x1234u;
    *eng16(LED_CH0_ADDR + 2u) = 0x5678u;

    led_set(CAN_CH0, LED_RX);
    CHECK(*eng16(LED_CH0_ADDR) == 0xA501u);
    led_set(CAN_CH0, LED_TX | LED_ERR);
    CHECK(*eng16(LED_CH0_ADDR) == 0xA507u);
    led_clear(CAN_CH0, LED_RX);
    CHECK(*eng16(LED_CH0_ADDR) == 0xA506u);
    led_set(CAN_CH1, LED_TX);
    CHECK(*eng16(LED_CH1_ADDR) == 0x5A02u);
    CHECK(*eng16(LED_CH0_ADDR - 2u) == 0x1234u);
    CHECK(*eng16(LED_CH0_ADDR + 2u) == 0x5678u);

    /* Literal address/width/direction checks independent of LED_ADDR(). */
    CHECK(host_led_access_addr[0] == 0x04000112UL);
    CHECK(host_led_access_width[0] == 16 && host_led_access_write[0] == 0);
    CHECK(host_led_access_width[1] == 16 && host_led_access_write[1] == 1);
    for (unsigned i = 0; i < host_led_access_count &&
                         i < HOST_LED_ACCESS_LOG_MAX; i++) {
        CHECK(host_led_access_width[i] == 16);
        if (host_led_access_addr[i] == 0x04000112UL) seen_ch0 = true;
        if (host_led_access_addr[i] == 0x04000152UL) seen_ch1 = true;
        CHECK(host_led_access_addr[i] == 0x04000112UL ||
              host_led_access_addr[i] == 0x04000152UL);
    }
    CHECK(seen_ch0 && seen_ch1);

    accesses = host_led_access_count;
    memcpy(snapshot, host_engine_window, sizeof snapshot);
    led_set((can_channel_t)2, LED_RX);
    led_set(CAN_CH0, 0);
    led_set(CAN_CH0, 0x08);
    led_set(CAN_CH1, 0x80);
    led_clear((can_channel_t)2, LED_RX);
    led_clear(CAN_CH0, 0);
    led_clear(CAN_CH0, 0x08);
    CHECK(host_led_access_count == accesses);
    CHECK(memcmp(snapshot, host_engine_window, sizeof snapshot) == 0);
}

static void test_led_driver_set_points(void)
{
    can_status_t status;
    can_frame_t frame = { .id = 0x123, .dlc = 1, .data = { 0x5A } };

    led_fixture();
    led_mock_rx();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == LED_RX);
    CHECK(*eng16(LED_CH1_ADDR) == 0);

    led_fixture();
    led_mock_tx();
    CHECK((*eng16(LED_CH0_ADDR) & LED_TX) == LED_TX);
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == 0);

    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_IR] = 0x20; /* BEI */
    can_get_status(CAN_CH0, &status);
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);

    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_TXERR] = 128;
    can_get_status(CAN_CH0, &status);
    CHECK(status.err == CAN_ERR_PASSIVE);
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);

    /* OFF and no-RBS never produce an RX event. */
    led_fixture();
    CHECK(!can_poll_frame(CAN_CH0, &frame));
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0;
    CHECK(!can_poll_frame(CAN_CH0, &frame));
    CHECK(*eng16(LED_CH0_ADDR) == 0);

    /* Failed TX submission/completion never produces a TX event. */
    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0;
    CHECK(can_send_frame(CAN_CH0, &frame) == CAN_TX_ERR_TBS_TIMEOUT);
    CHECK((*eng16(LED_CH0_ADDR) & LED_TX) == 0);

    /* CH1 uses its own register in the real driver paths. */
    led_fixture();
    can_test_set_state(CAN_CH1, CAN_ST_OPERATIONAL);
    host_sja_regs[1][TEST_SJA_SR] = 0x01;
    host_sja_regs[1][TEST_SJA_WIN] = 0x08;
    host_sja_regs[1][TEST_SJA_WIN + 1] = 0x20;
    host_sja_regs[1][TEST_SJA_WIN + 2] = 0;
    CHECK(can_poll_frame(CAN_CH1, &frame));
    CHECK((*eng16(LED_CH1_ADDR) & LED_RX) == LED_RX);
    CHECK(*eng16(LED_CH0_ADDR) == 0);

    led_fixture();
    can_test_set_state(CAN_CH1, CAN_ST_OPERATIONAL);
    host_sja_regs[1][TEST_SJA_SR] = 0x0C;
    host_sja_regs[1][TEST_SJA_IR] = 0x02;
    CHECK(can_send_frame(CAN_CH1, &frame) == CAN_TX_OK);
    CHECK((*eng16(LED_CH1_ADDR) & LED_TX) == LED_TX);
    CHECK(*eng16(LED_CH0_ADDR) == 0);
}

static void test_led_clock_fraction(void)
{
    uint32_t ms = 0;
    uint32_t fraction = 0;

    fraction = hal_led_fraction_step(fraction, &ms);
    CHECK(ms == 0 && fraction == 1000);
    fraction = hal_led_fraction_step(fraction, &ms);
    CHECK(ms == 1 && fraction == 670);

    ms = 0;
    fraction = 0;
    for (unsigned i = 0; i < 1330; i++)
        fraction = hal_led_fraction_step(fraction, &ms);
    CHECK(ms == 1000 && fraction == 0);
}

static void test_led_hold_and_error_clear(void)
{
    can_status_t status;
    unsigned accesses;

    /* Completely idle tasks perform no MMIO at all. */
    led_fixture();
    led_task();
    accesses = host_led_access_count;
    host_led_ms = 1000;
    led_task();
    CHECK(host_led_access_count == accesses);

    /* RX hold restarts on every event; cleared idle state stays silent. */
    led_fixture();
    led_mock_rx();
    led_task();
    host_led_ms = 50;
    led_mock_rx();
    led_task();
    host_led_ms = 124;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == LED_RX);
    host_led_ms = 125;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == 0);
    accesses = host_led_access_count;
    host_led_ms = 1000;
    led_task();
    led_task();
    CHECK(host_led_access_count == accesses);

    /* RX also timestamps the event, not the first observing task. */
    led_fixture();
    led_mock_rx();
    hal_busy_wait_ms(50);
    led_task();
    host_led_ms = 74;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == LED_RX);
    host_led_ms = 75;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == 0);

    /* Busy-wait time counts towards the LED-only millisecond deadline. */
    led_fixture();
    led_mock_tx();
    hal_busy_wait_ms(50);
    CHECK(host_led_ms == 50);
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_TX) == LED_TX);
    host_led_ms = 74;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_TX) == LED_TX);
    hal_busy_wait_ms(1);
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_TX) == 0);

    /* Unrelated ALI does not extend a BEI hold. */
    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_IR] = 0x20;
    can_get_status(CAN_CH0, &status);
    led_task();
    host_led_ms = 50;
    host_sja_regs[0][TEST_SJA_IR] = 0x40;
    can_get_status(CAN_CH0, &status);
    led_task();
    host_led_ms = 74;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);
    host_led_ms = 75;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == 0);

    /* BUSOFF entry and recovery before the first task still get a full hold. */
    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x80;
    can_get_status(CAN_CH0, &status);
    CHECK(status.err == CAN_BUSOFF);
    host_sja_regs[0][TEST_SJA_SR] = 0;
    host_sja_regs[0][TEST_SJA_TXERR] = 0;
    can_get_status(CAN_CH0, &status);
    CHECK(status.err == CAN_ERR_ACTIVE);
    hal_busy_wait_ms(50);
    CHECK(host_led_ms == 50);
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);
    host_led_ms = 74;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);
    host_led_ms = 75;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == 0);

    /* Persistent bus-off inhibits clear; recovery permits an expired clear. */
    led_fixture();
    can_test_set_state(CAN_CH0, CAN_ST_OPERATIONAL);
    host_sja_regs[0][TEST_SJA_SR] = 0x80;
    can_get_status(CAN_CH0, &status);
    led_task();
    host_led_ms = 500;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == LED_ERR);
    host_sja_regs[0][TEST_SJA_SR] = 0;
    can_get_status(CAN_CH0, &status);
    CHECK(status.err == CAN_ERR_ACTIVE);
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_ERR) == 0);

    /* Unsigned millisecond wrap retains the exact 75 ms hold. */
    led_fixture();
    host_led_ms = UINT32_MAX - 50u;
    led_mock_rx();
    led_task();
    host_led_ms = 23;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == LED_RX);
    host_led_ms = 24;
    led_task();
    CHECK((*eng16(LED_CH0_ADDR) & LED_RX) == 0);
}
#endif

int main(void)
{
    /* FI encoding: FF<<7 | RTR<<6 | DLC */
    can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false };
    CHECK(can_fi_from_frame(&f) == 0x08);
    f.rtr = true;      CHECK(can_fi_from_frame(&f) == 0x48);
    f.rtr = false; f.extended = true; f.dlc = 2;
    CHECK(can_fi_from_frame(&f) == 0x82);

    /* std ID decode from RX window (oracle case: ID 0x100) */
    {   uint8_t win[3] = { 0x08, 0x20, 0x00 };   /* (0x2000)>>5 = 0x100 */
        uint32_t id;
        CHECK(can_decode_std_id(win, &id) == 0);
        CHECK(id == 0x100);
    }
    /* ext ID decode: 29-bit pattern 0x1ABCDEF -> (b1..b4)>>3 */
    {   uint32_t id29 = 0x1ABCDEF;
        uint32_t v = id29 << 3;
        uint8_t win[5] = { 0x88,
            (uint8_t)(v>>24), (uint8_t)(v>>16), (uint8_t)(v>>8), (uint8_t)v };
        uint32_t out;
        CHECK(can_decode_ext_id(win, &out) == 0);
        CHECK(out == id29);
    }
    /* DLC from FI */
    CHECK(can_dlc_from_fi(0x08) == 8);
    /* v1.08: FI DLC 9..15 (reserved) caps at 8 so data copies stay in-bounds */
    CHECK(can_dlc_from_fi(0x4F) == 8);
    CHECK(can_dlc_from_fi(0xF9) == 8);   /* reserved nibble 9 also capped */
    CHECK((can_fi_from_frame(&(can_frame_t){ .dlc = 15 }) & 0x0F) == 8);

    /* error model: corrected thresholds */
    CHECK(can_error_state_from(0)    == CAN_ERR_ACTIVE);
    CHECK(can_error_state_from(127)  == CAN_ERR_ACTIVE);   /* 127 alone is ambiguous; SR.BS decides */
    CHECK(can_error_state_from(128)  == CAN_ERR_PASSIVE);
    CHECK(can_error_state_from(255)  == CAN_ERR_PASSIVE);

    /* BTR table: 500k oracle-verified values must never drift */
    {   uint8_t b0, b1;
        CHECK(can_btr_for_bitrate(500000, &b0, &b1) == 0);
        CHECK(b0 == 0x00 && b1 == 0x1C);
        CHECK(can_btr_for_bitrate(123456, &b0, &b1) != 0);
    }
#ifdef HOST_TESTS
    test_error_decode();
    test_error_decode_individual_bits();
    test_ctrlmode();
    test_clear_error_counters();
    test_init_counter_readback();
    test_reinit_wedge();
    test_post_start_counter_verify();
    test_tx_stall_self_heal();
    test_tx_completion();
    test_ch1_path();
    test_led_rmw_and_validation();
    test_led_driver_set_points();
    test_led_clock_fraction();
    test_led_hold_and_error_clear();
#endif
    printf(failures ? "FAILURES: %d\n" : "ALL PASS\n", failures);
    return failures ? 1 : 0;
}
