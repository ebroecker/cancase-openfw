/* main.c, cooperative superloop ("OSEK as a pattern", no kernel).
 * Deterministic task table, exactly like the proven bring-up runs:
 * the OEM also uses a cooperative scheduler with the FPGA handling alarms.
 */
#include "cancase/board_hal.h"
#include "cancase/candriver.h"
#include "cancase/led.h"
#include "cancase/op_dispatch.h"

/* Identity string: fwloader.py greift dieses Literal im Image ab, um
 * "unsere" FW zu erkennen (alive_reload / native reload). Spaeter soll
 * der runtime-0x33-Dialog damit antworten (OEM antwortet b'\x90...READ_MEM_REQ...'). */
/* Build-selbstbeschreibender Ident (2026-12-18): Version + Selftest-Zustand
 * sind am 0x33-Reply direkt unterscheidbar. */
#ifdef CANCASE_NO_SELFTEST
const char fw_ident[] __attribute__((used)) =
    "openfw cancase-openfw v0.21";
#else
const char fw_ident[] __attribute__((used)) =
    "openfw cancase-openfw v0.21-selftest";
#endif

/* --- OSEK-pattern task table --------------------------------------------- */
typedef void (*task_fn_t)(void);
typedef struct {
    const char *name;
    task_fn_t   fn;
    uint16_t    period_lticks;   /* scheduling period in loop ticks */
    uint16_t    elapsed;
} task_t;

#define CANCASE_RX_MAX_PER_PASS 8u  /* Frames je Kanal und Superloop-Pass */

static can_frame_t g_rx[2];
static void task_can_rx(void) {
    /* can_poll_frame() ist fuer OFF-Kanaele bereits ohne SJA-Zugriff
     * gesperrt. CH1 wird somit erst nach Host-0x25(ch=1) aktiv. */
    for (unsigned ch = 0; ch < 2; ch++) {
        for (unsigned i = 0;
             i < CANCASE_RX_MAX_PER_PASS &&
             can_poll_frame((can_channel_t)ch, &g_rx[ch]);
             i++)
            usb_backend_slcan.on_rx((can_channel_t)ch, &g_rx[ch]);
    }
}
static void task_can_health(void) {
    for (unsigned ch = 0; ch < 2; ch++) {
        can_status_t st;

        /* Erst RAM pruefen: fuer nie initialisierte Kanaele darf weder
         * Health noch Bus-Off-Policy einen Hardware-Zugriff ausloesen. */
        can_get_status_ram((can_channel_t)ch, &st);
        if (st.state == CAN_ST_OFF)
            continue;
        can_get_status((can_channel_t)ch, &st);
        if (st.state == CAN_ST_OPERATIONAL && (st.sr & 0x80) &&
            can_busoff_get_policy((can_channel_t)ch) == CAN_BUSOFF_AUTO) {
            /* AUTO (11.3): auch das Recovery-Ergebnis muss in 0x46[2]
             * sichtbar bleiben, insbesondere das eigene Post-Check -2. */
            int rc = can_busoff_recovery((can_channel_t)ch);
            usb_backend_diag_set_can_init_ch((can_channel_t)ch, rc);
        }
        usb_backend_slcan.on_status((can_channel_t)ch, &st);
    }
}
static void task_led(void) { led_task(); }
static void task_usb(void) { usb_backend_slcan.poll(); }

/* v1.07 E2: bring-up ran BC_RECV and the SJA/RXB access strictly
 * sequentially inside one op handler. The superloop interleaves them at
 * MHz rate — suspected engine-mailbox wedge (dbg_v6..v0.36). This task
 * restores the proven serialization: BC_RECV first, THEN the RX drain. */
#if CANCASE_SERIALIZE
static void task_usb_can(void) {
    usb_backend_slcan.poll();
    task_can_rx();
}
#endif
static void task_heartbeat(void) { hal_heartbeat_tick(); }

/* SELFTEST TX (first hardware runs, 9.53): cyclic std frame 0x100 DLC 8,
 * data 55 aa 55 aa 55 aa 55 aa, one frame per ~250 ms (333 lticks at
 * 1330/s). Observable by the stick/oracle on the bus WITHOUT any USB
 * transport, exercising the full proven TX path (SJA + engine + e6).
 * Disable via -DCANCASE_NO_SELFTEST once slcan end-to-end works. */
#ifndef CANCASE_NO_SELFTEST
static void task_selftest_tx(void) {
    static uint16_t presc;
    can_frame_t f = { .id = 0x100, .dlc = 8, .extended = false, .rtr = false };
    static const uint8_t pat[8] = { 0x55,0xAA,0x55,0xAA,0x55,0xAA,0x55,0xAA };
    for (int i = 0; i < 8; i++) f.data[i] = pat[i];
    if (++presc < 333) return;
    presc = 0;
    can_send_frame(CAN_CH0, &f);
}
#endif
static void task_ltick(void)  { hal_ltick_step(); }

static task_t tasks[] = {
    { "ltick",      task_ltick,      1,    0 },
    { "can_rx",     task_can_rx,     1,    0 },
    { "usb",        task_usb,        1,    0 },
#if CANCASE_SERIALIZE
    { "usb_can",    task_usb_can,    1,    0 },  /* sequential merge (E2) */
#endif
    { "can_health", task_can_health, 100,  0 },
    { "led",        task_led,        10,   0 },   /* ~7.5 ms clear quantization */
    { "heartbeat",  task_heartbeat,  1330, 0 },   /* ~1 s at 1330 ticks/s */
#ifndef CANCASE_NO_SELFTEST
    { "selftest_tx", task_selftest_tx, 1,    0 },   /* prescaled: 1 frame/250 ms */
#endif
};

/* v1.07 MIN-LOOP DISCRIMINATOR: bring-up-image-identischer Idle:
 * kein hal_init, keine CAN-Init, keine Tasks — nur BC_RECV mit
 * spin(2000)-Pause (~3 kHz) wie der Bring-up-Loop. GRUEN => der Trigger
 * sitzt in hal_init/can_init/Einzel-Tasks; dann Stufe 2: + hal_init,
 * Stufe 3: + Tasks einzeln. */
#ifndef CANCASE_IDLE_MIN
#define CANCASE_IDLE_MIN 0
#endif
#define CANCASE_USB_PACE 2000   /* loop pause in iters (~0.3 ms) */

int main(void)
{
    hal_bootinfo_t boot;
#if CANCASE_IDLE_MIN
    /* bring-up-identischer Idle: kein hal_init, keine CAN-Init, und —
     * v1.07-Fund — KEIN EINZIGER Write an 0xFFFF8000+ (das ist der
     * AT91X40 SYSTEM TIMER, kein Watchdog! Die Bring-up-FW hat ihn
     * explizit NIE beschrieben: "werden von uns NIE beschrieben").
     * Unser hal_wdt_disarm/arm_kick schrieb ST_CR/ST_PIMR kaputt. */
    usb_backend_slcan.init();
    for (;;) {
        usb_backend_slcan.poll();
        { volatile uint32_t n = CANCASE_USB_PACE; while (n--) { } }
    }
#else
    /* Phase B: init return values are evaluated and recorded. On hal_init
     * failure we STILL bring up the USB backend so the host can read the
     * diagnostics (op 0x46) and run the 0x44 step ladder — we never claim
     * a ready channel after a failed init (no silent HAL_BAD_STATE). */
    hal_status_t hal_rc = hal_init(&boot);   /* reads WD state BEFORE anything */
    usb_backend_diag_set_init((int)hal_rc, boot.restore_err);

    /* v1.06 open item: log boot.watchdog_was_armed (bootcode leaves the WD
     * DISARMED, proven 9.50). We arm ONCE, AFTER init, see below. */
    (void)boot;

    can_config_t cfg = { .bitrate = 500000, .acceptance_mask = 0xFFFFFFFF };
#ifndef CANCASE_NO_CANINIT
    if (hal_rc == HAL_OK) {
        int rc = can_init_channel(CAN_CH0, &cfg);
        usb_backend_diag_set_can_init(rc);   /* 0 ok / -1 Init / -2 Post-Check */
    } else
#endif
    {
        usb_backend_diag_set_can_init(-1000);/* skipped: hal_init failed/off */
    }
    usb_backend_slcan.init();

    /* ARM THE WD AFTER INIT (9.54, learned on hardware): the WD timeout
     * (CMR=0x3700) is shorter than the channel bring-up (>60 ms of proven
     * busy waits in the doorbell dances), so arming first = guaranteed WD
     * reset during init (measured: bootcode answered after the first boot).
     * Arming here guards exactly the superloop; hangs during init stay
     * silent (no WD), hangs in the loop reset to the bootcode. */
    /* v1.07 WD-DISCRIMINATOR: hal_wdt_kick writes the 16-B key 0xC071,
     * the bring-up/Original used the 32-B 0xA5000001 restart write. If the
     * 16-B key is invalid, the WD resets us after CMR=0x3700 regardless of
     * loop health — matching every unexplained 5-17 s wedge. DISARM the WD
     * here (CANCASE_WDT_DISARM=1) to test: if all wedges vanish, the kick
     * semantics are the bug. */
#if CANCASE_WDT_DISARM
    hal_wdt_disarm();
#else
    hal_wdt_arm_kick();
#endif

/* A/B: set CANCASE_TASK_USB=0 to run WITHOUT the usb task (BC_RECV
 * polling) — discriminates usb/can_rx interleaving vs. plain RX access. */
#ifndef CANCASE_TASK_USB
#define CANCASE_TASK_USB 1
#endif
/* v1.07 E2: merge usb+can_rx into ONE sequential task (bring-up shape). */
#ifndef CANCASE_SERIALIZE
#define CANCASE_SERIALIZE 0
#endif
/* v1.07: disarm WD after init (wedge discriminator, see main-loop) */
#ifndef CANCASE_WDT_DISARM
#define CANCASE_WDT_DISARM 0
#endif

    for (;;) {
        for (unsigned i = 0; i < sizeof(tasks)/sizeof(tasks[0]); i++) {
            task_t *t = &tasks[i];
            if (t->fn == task_usb && !CANCASE_TASK_USB) continue;
            if (t->fn == task_usb && CANCASE_SERIALIZE) continue;   /* merged below */
            if (t->fn == task_can_rx && CANCASE_SERIALIZE) continue;
            if (++t->elapsed >= t->period_lticks) {
                t->elapsed = 0;
                t->fn();
            }
        }
        { volatile uint32_t n = CANCASE_USB_PACE; while (n--) { } }  /* bring-up pacing */
        hal_wdt_kick();              /* single kick point, loop end only */
    }
#endif /* !CANCASE_IDLE_MIN */
}
