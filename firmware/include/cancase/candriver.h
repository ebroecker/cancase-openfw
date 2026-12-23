/* cancase-openfw, Layer 2: SJA1000 PeliCAN CAN driver (both channels).
 * Recipes verified against the original firmware and a slcan oracle.
 */
#ifndef CANCASE_CANDRIVER_H
#define CANCASE_CANDRIVER_H

#include "board_hal.h"

typedef enum {
    CAN_CH0 = 0, CAN_CH1 = 1
} can_channel_t;

/* error model (corrected!): error-active <=127, error-passive 128..255,
 * bus-off >255. TXERR reads 127 at bus-off. TCS/TI in error-passive is
 * an ABORT, not a success. */
typedef enum {
    CAN_ERR_ACTIVE = 0, CAN_ERR_PASSIVE, CAN_BUSOFF
} can_error_state_t;

/* can_send_frame()-Ergebnis: Submission und tatsaechlicher TX-Abschluss
 * werden getrennt gemeldet. 0 = TCS+TI mit TEC<128; -2 = TBS-Timeout,
 * -3 = Completion-Timeout (nach endlichem AT/Self-Heal), -6 = TI ohne TCS
 * oder Error-Passive-Abort via TEC>=128. RXERR/REC vetoed niemals ein
 * TX-Verdikt; es wirkt weiter ueber can_error_state_from_counters(). */
typedef enum {
    CAN_TX_OK = 0,
    CAN_TX_ERR_STATE = -1,
    CAN_TX_ERR_TBS_TIMEOUT = -2,
    CAN_TX_ERR_COMPLETION_TIMEOUT = -3,
    CAN_TX_ERR_BUS = -4,
    CAN_TX_ERR_BUSOFF = -5,
    CAN_TX_ERR_NOT_CONFIRMED = -6
} can_tx_result_t;

typedef enum {  /* state machine; legal transitions only */
    CAN_ST_OFF = 0, CAN_ST_INIT, CAN_ST_STOPPED,   /* RM set, no xcvr */
    CAN_ST_LISTEN_ONLY, CAN_ST_OPERATIONAL, CAN_ST_BUSOFF_RECOVERING
} can_state_t;

typedef struct {
    uint32_t id;
    uint8_t  dlc;
    bool     extended;
    bool     rtr;
    uint8_t  data[8];
    uint32_t ltick;    /* soft timestamp (see board_hal.h) */
} can_frame_t;

typedef enum {
    CAN_EV_NONE = 0, CAN_EV_RX, CAN_EV_TX_DONE, CAN_EV_ERROR_PASSIVE,
    CAN_EV_BUS_OFF, CAN_EV_DATA_OVERRUN, CAN_EV_ARB_LOST
} can_event_kind_t;

typedef struct {
    can_event_kind_t kind;
    can_frame_t      frame;   /* valid for CAN_EV_RX */
    can_channel_t    ch;
} can_event_t;

/* Letzter TX-Abschluss als RAM-Snapshot fuer den Diagnose-Op 0x48.
 * Alle Registerwerte stammen aus demselben Completion-Sample; IR wurde
 * beim Lesen geloescht, bleibt hier aber als Snapshot erhalten. */
typedef struct {
    uint32_t sequence;
    uint8_t  sr, ir, ecc;
    uint8_t  err;
    uint8_t  tec_before, tec_after, rxerr_after;
    int8_t   rc;
    uint8_t  polls;
    uint8_t  valid;
} can_tx_trace_t;

typedef struct {
    can_state_t      state;
    can_error_state_t err;
    uint8_t          sr, ir, txerr, rxerr;
    uint32_t         ltick;   /* sanity/heartbeat field (0.30 % jitter) */
    uint32_t         rx_count, tx_count, busoff_count;
    uint32_t         bus_error_count, arb_lost_count, overrun_count;
    uint32_t         err_passive_count, err_warning_count;
    uint8_t          last_ecc, last_alc;
} can_status_t;

typedef struct {
    uint32_t bitrate;        /* 125000, 250000, 500000, 1000000 */
    uint8_t  btr0, btr1;     /* raw override (CANoe-style sampling games) */
    bool     use_raw_btr;
    uint32_t acceptance_id, acceptance_mask;
    bool     listen_only;
    bool     loopback;
    bool     triple_sampling;
} can_config_t;

/* ---- lifecycle ---------------------------------------------------------- */
/* can_init_channel()/can_busoff_recovery(): -1 = bestehender Init-Fehler,
 * -2 = TEC/REC auch nach dem einen Post-Start-Retry nicht verifiziert.
 * Der Wert landet als int8 in 0x46 Payload[2] (can_init_rc). */
typedef enum {
    CAN_INIT_ERR_GENERIC = -1,
    CAN_INIT_ERR_COUNTER_VERIFY = -2
} can_init_result_t;

int  can_init_channel(can_channel_t ch, const can_config_t *cfg);
#ifdef CANCASE_022_STAGE
/* Nur fuer die expliziten 0x22-Stage-Bisect-Builds; Boot/Recovery bleiben
 * auf can_init_channel() und damit unveraendert. */
int  can_init_channel_022(can_channel_t ch, const can_config_t *cfg);
#endif
int  sja_full_init(can_channel_t ch, const can_config_t *cfg);
int  can_clear_error_counters(can_channel_t ch); /* nur RM + TEC/REC */
int  can_set_state(can_channel_t ch, can_state_t st);
int  can_set_baudrate(can_channel_t ch, uint32_t bitrate); /* only in STOPPED/RM */
int  can_set_btr(can_channel_t ch, uint8_t btr0, uint8_t btr1);   /* ditto */
int  can_set_filter(can_channel_t ch, uint32_t id, uint32_t mask, bool ext);
void can_close_channel(can_channel_t ch);

/* ---- data path ---------------------------------------------------------- */
int  can_send_frame(can_channel_t ch, const can_frame_t *f);  /* CMR + Completion */
bool can_poll_frame(can_channel_t ch, can_frame_t *out);      /* RBS->RRB */

/* ---- status / recovery --------------------------------------------------- */
void can_get_status(can_channel_t ch, can_status_t *out);
void can_get_status_ram(can_channel_t ch, can_status_t *out);  /* no SJA access */
void can_get_tx_trace(can_channel_t ch, can_tx_trace_t *out);  /* RAM only */
/* read order matters: capture registers (ALC/ECC) BEFORE IR (AN97076) */

int  can_busoff_recovery(can_channel_t ch);  /* 11.3 mirror: e6-off, re-init,
                                               channel start, e6-on         */
/* policy: automatic recovery with backoff, or notify host only */
typedef enum { CAN_BUSOFF_AUTO, CAN_BUSOFF_NOTIFY } can_busoff_policy_t;
void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p);
can_busoff_policy_t can_busoff_get_policy(can_channel_t ch);

/* optional IRQ RX (AIC 16/17); polling remains the proven default */
typedef void (*can_rx_cb_t)(can_channel_t ch, can_frame_t *f);
int  can_activate_irq_rx(can_channel_t ch, can_rx_cb_t cb);
void can_deactivate_irq_rx(can_channel_t ch);

/* ---- pure helpers (host-testable, no hardware) --------------------------- */
uint8_t  can_btr_for_bitrate(uint32_t bitrate, uint8_t *btr0, uint8_t *btr1);
uint8_t  can_fi_from_frame(const can_frame_t *f);   /* FF<<7 | RTR<<6 | DLC  */
int      can_decode_std_id(const volatile uint8_t *rxbuf, uint32_t *id);
int      can_decode_ext_id(const volatile uint8_t *rxbuf, uint32_t *id);
uint8_t  can_dlc_from_fi(uint8_t fi);
can_error_state_t can_error_state_from(uint8_t txerr);
can_error_state_t can_error_state_from_counters(uint8_t txerr, uint8_t rxerr);

#ifdef HOST_TESTS
/* Host-only Testhooks, siehe candriver.c. */
void can_test_reset(void);
void can_test_set_state(can_channel_t ch, can_state_t state);
void can_test_set_loopback(can_channel_t ch, bool loopback);
#endif

#endif /* CANCASE_CANDRIVER_H */
