/* cancase-openfw, Layer 1: board / FPGA-engine HAL.
 * All register semantics reverse-engineered and oracle-verified
 * (protocol artifact sections 9.x, 10, 11; doc/FINDINGS.md).
 */
#ifndef CANCASE_BOARD_HAL_H
#define CANCASE_BOARD_HAL_H

#include <stdint.h>
#include <stdbool.h>

/* ---- memory map (verified) -------------------------------------------- */
#define ENGINE_BASE        0x04000000UL  /* FPGA engine / USB glue          */
#define ENGINE_DOORBELL    (ENGINE_BASE + 0x00)
#define ENGINE_E6          (ENGINE_BASE + 0x06)  /* 16-bit RMW only, flickers */
#define GCH(n)             (ENGINE_BASE + 0x100UL + 0x40UL * (n))
#ifdef HOST_TESTS
/* Host-only MMIO-Attrappe: das Array ersetzt das physische SJA-Fenster.
 * host_sja_read() logs reads and models IR clear-on-read. */
#define HOST_SJA_REG_COUNT     0x20u
#define HOST_SJA_READ_LOG_MAX  128u
extern uint8_t host_sja_regs[2][HOST_SJA_REG_COUNT];
extern unsigned host_sja_read_count;
extern unsigned host_sja_read_log[HOST_SJA_READ_LOG_MAX];
#define HOST_HAL_EVENT_LOG_MAX   256u
#define HOST_HAL_EV_SJA_WRITE    1u
#define HOST_HAL_EV_WAIT_MS      2u
#define HOST_HAL_EV_XCVR_DISABLE 3u
#define HOST_HAL_EV_AIC_CLEAR    4u
#define HOST_HAL_EV_XCVR_ENABLE  5u
extern unsigned host_hal_event_count;
extern unsigned host_hal_event_types[HOST_HAL_EVENT_LOG_MAX];
extern uint32_t host_hal_event_values[HOST_HAL_EVENT_LOG_MAX];
#define HOST_ENGINE_WINDOW_WORDS 0x100u
extern uint16_t host_engine_window[HOST_ENGINE_WINDOW_WORDS];
extern uint32_t host_ltick;
extern uint32_t host_led_ms;
/* Optionaler Host-Hook nach einem Mock-Write, z.B. um das SJA-Verhalten
 * nach CMR (TCS/TI/BEI und TEC) deterministisch zu simulieren. */
extern void (*host_sja_write_hook)(unsigned ch, unsigned reg, uint8_t value);
/* Optionaler Hook VOR einem Mock-Read, z.B. fuer spaetes TCS. */
extern void (*host_sja_read_hook)(unsigned ch, unsigned reg);
uint8_t host_sja_read(unsigned ch, unsigned reg);
void host_sja_write(unsigned ch, unsigned reg, uint8_t value);
void host_sja_mock_reset(void);
#define SJA_BASE(n)        ((uintptr_t)host_sja_regs[(n)])
#else
#define SJA_BASE(n)        ((n) == 0 ? 0x03000000UL : 0x03000100UL)
extern volatile uint32_t hal_led_ms_now;
#endif
#define FPGA_WINDOW        0x02000000UL        /* glue/FPGA config          */
#define PIO_BASE           0xFFFF0000UL
#define PIO_PDR            (PIO_BASE + 0x04)   /* CAN-IRQ pins -> periph    */
#define AIC_BASE           0xFFFFF000UL
/* AIC offsets: PROVEN = 0x120-family (0x2d284-mirror: ICCR 0xFFFFF128 =
 * 0x10000 for ch0). The +0x20/+0x28 variant of the first skeleton was
 * wrong by 0x100 (would hit the AIC_SMR region instead). */
#define AIC_IECR           (AIC_BASE + 0x120)
#define AIC_IDCR           (AIC_BASE + 0x124)
#define AIC_ICCR           (AIC_BASE + 0x128)
#define EBI_CSA(n)         (0xFFE00004UL + 4UL * (n))  /* CSA1/2/3        */
#define PIG_SPI_BASE       0xFFFD0000UL
#define WD_OMR             0xFFFF8000UL        /* NOT a System Timer!       */
#define WD_CMR             (WD_OMR + 4)
#define WD_CR              (WD_OMR + 8)

/* engine 16-bit registers of the detect/harvest chain (proven, stage 29) */
#define ENGINE_E0          (ENGINE_BASE + 0x00)  /* doorbell bank          */
#define ENGINE_E4          (ENGINE_BASE + 0x04)
#define ENGINE_E20         (ENGINE_BASE + 0x20)  /* harvest word 0         */
#define ENGINE_E22         (ENGINE_BASE + 0x22)  /* harvest word 1         */
#define ENGINE_E24         (ENGINE_BASE + 0x24)  /* harvest word 2         */
#define ENGINE_E26         (ENGINE_BASE + 0x26)  /* detect state, bits 2:0 */
#define ENGINE_E66         (ENGINE_BASE + 0x66)  /* piggy reset pulse      */
#define GCH_CH_EN(n)       (GCH(n) + 0x0C)     /* 0x2596c enable bits       */

/* engine register access (16-bit, little-endian in dumps) */
static inline volatile uint16_t *eng16(uint32_t addr) {
#ifdef HOST_TESTS
    return &host_engine_window[(addr - ENGINE_BASE) / 2u];
#else
    return (volatile uint16_t *)(uintptr_t)addr;
#endif
}

/* ---- API ---------------------------------------------------------------- */
typedef enum { HAL_OK = 0, HAL_TIMEOUT = -1, HAL_BAD_STATE = -2 } hal_status_t;

typedef struct {
    uint16_t wd_omr_boot;   /* WD state as the boot code left it (v1.06!)  */
    uint16_t wd_cmr_boot;
    uint16_t wd_cr_boot;
    bool     watchdog_was_armed;
    uint32_t ltick_hz;       /* loop-tick rate, calibrated per run (~1330)  */
    /* detect/harvest results (v1.06 chain, oracle-verified stage 29)     */
    bool     detect_ok;      /* (e26 & 7) == 4 && e4 >= 0x2E reached        */
    uint16_t harvest_w[3];   /* engine+0x20/22/24 words                     */
    uint32_t csa[3];        /* EBI CSA1/2/3 after writeback + safety       */
    uint8_t  restore_err;    /* 0x61 RM-entry / 0x60 win[3] / 0 = ok        */
} hal_bootinfo_t;

/* Complete proven engine bring-up (stage 29 chain): PIO init, e66 pulse,
 * e6=0x000F kick, detect doorbell 0x400 + poll, harvest -> EBI CSA
 * writeback + safety call, per-channel restore (e6 pulse, RM entry,
 * CDR|0x80, win[3] check). MUST run before any SJA access. */
hal_status_t hal_init(hal_bootinfo_t *info);

/* per-channel start steps, in proven order (see candriver.c)            */
hal_status_t hal_pio_can_pins(unsigned ch);   /* PIO_PDR 0x200<<ch        */
hal_status_t hal_aic_sja_clear(unsigned ch); /* ICCR 0x10000<<ch @0x128  */
hal_status_t hal_doorbell_channel(unsigned ch); /* DB-RMW (e0&0x33E)|... */
hal_status_t hal_engine_channel_flow(unsigned ch);   /* 0x2596c mirror    */
hal_status_t hal_engine_doorbell_dances(void);        /* |=0x300,0x0e,0x80 */
hal_status_t hal_engine_dir_masks(unsigned ch, bool preserve_other); /* GCH masks 0x000f  */
hal_status_t hal_engine_warm_values(unsigned ch, bool preserve_other); /* GCH-Warmwerte, FPGA */
hal_status_t hal_e0_cleanup(void);           /* e0 &= ~0x400             */

/* e6 transceiver control: RMW only; enable AFTER channel start (proven!) */
void hal_transceiver_enable(unsigned ch);   /* e6 |=  (0x10 << ch) */
void hal_transceiver_disable(unsigned ch);  /* e6 &= ~(0x10 << ch) */

/* watchdog: original constant set (function 0x30f40 of the OEM firmware) */
#define WD_KEY_RESTART   0xC071u
#define WD_OMR_DISARM    0x2340u
#define WD_OMR_ARM_RSTEN 0x2343u
#define WD_CMR_OEM       0x3700u
void hal_wdt_read_state(uint16_t *omr, uint16_t *cmr, uint16_t *cr);
void hal_wdt_disarm(void);
void hal_wdt_arm_kick(void);   /* arm (WDEN|RSTEN); kick happens in main loop */
void hal_wdt_kick(void);       /* single kick point: END of main loop only   */

/* soft timestamp: free-running loop tick (provisional vts, jitter ~0.3 %),
 * per-run calibrated against the host raster. Not a wall clock; load-dependent.
 */
uint32_t hal_ltick(void);
uint32_t hal_ltick_from(uint32_t since);   /* ticks since given snapshot */
/* LED-only monotonic milliseconds; includes hal_busy_wait_ms() time. */
static inline __attribute__((always_inline)) uint32_t hal_led_fraction_step(
    uint32_t fraction, volatile uint32_t *ms)
{
    fraction += 1000u;
    if (fraction >= 1330u) {
        fraction -= 1330u;
        (*ms)++;
    }
    return fraction;
}
uint32_t hal_led_millis(void);
void     hal_busy_wait_ms(uint32_t ms);    /* calibrated spin, see board_hal.c */
void     hal_ltick_step(void);             /* call once per main-loop pass  */
void     hal_ltick_calibrate(void);        /* TODO: engine-slot tie-in (9.44.2) */

/* piggy (transceiver modules only, no CAN logic on them!) */
typedef enum { PIGGY_UNKNOWN, PIGGY_HS, PIGGY_LOWSPEED_OPTO } piggy_type_t;
piggy_type_t hal_piggy_detect(unsigned ch);  /* SPI dialog @0xFFFD0000, stub */

/* debug heartbeat: PIO toggle + SRAM counter (kept from the proof runs) */
void hal_heartbeat_init(void);
void hal_heartbeat_tick(void);
uint32_t hal_heartbeat_count(void);

/* ---- engine channel-context writes (bring-up recipe, proven) ----------- */
hal_status_t hal_engine_channel_flow(unsigned ch);   /* 0x2596c mirror    */
hal_status_t hal_engine_doorbell_dances(void);        /* |=2, |=0x300,...  */
hal_status_t hal_engine_dir_masks(unsigned ch, bool preserve_other); /* GCH+0x00 */

#endif /* CANCASE_BOARD_HAL_H */
