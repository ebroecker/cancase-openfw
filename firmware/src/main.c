/* main.c, cooperative superloop ("OSEK as a pattern", no kernel).
 * Deterministic task table, exactly like the proven bring-up runs:
 * the OEM also uses a cooperative scheduler with the FPGA handling alarms.
 */
#include "cancase/board_hal.h"
#include "cancase/candriver.h"
#include "cancase/led.h"
#ifndef CANCASE_NO_SELFTEST
#include "cancase/selftest.h"
#endif
#include "cancase/op_dispatch.h"

/* Identity string: fwloader.py extracts this literal from the image to
 * recognize "our" FW (alive_reload / native reload). Later the runtime-0x33
 * dialog should answer with it (OEM answers b'\x90...READ_MEM_REQ...'). */
/* Self-describing build identity (2026-12-18): version + selftest state
 * are directly distinguishable in the 0x33 reply. */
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

#define CANCASE_RX_MAX_PER_PASS 8u  /* frames per channel and superloop pass */

static can_frame_t g_rx[2];
static void task_can_rx(void) {
    /* can_poll_frame() is already blocked for OFF channels without SJA access.
     * CH1 therefore becomes active only after host 0x25 (ch=1). */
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

        /* Check RAM first: for never-initialized channels, neither
         * health nor bus-off policy may trigger a hardware access. */
        can_get_status_ram((can_channel_t)ch, &st);
        if (st.state == CAN_ST_OFF)
            continue;
        can_get_status((can_channel_t)ch, &st);
        if (st.state == CAN_ST_OPERATIONAL && (st.sr & 0x80) &&
            can_busoff_get_policy((can_channel_t)ch) == CAN_BUSOFF_AUTO) {
            /* AUTO (11.3): the recovery result must also remain visible in 0x46[2],
             * particularly the -2 from the post-check itself. */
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

/* v1.07 MIN-LOOP DISCRIMINATOR: idle identical to the bring-up image:
 * no hal_init, no CAN init, no tasks — only BC_RECV with
 * spin(2000) pause (~3 kHz) like the bring-up loop. GREEN => the trigger
 * is in hal_init/can_init/individual tasks; then stage 2: + hal_init,
 * stage 3: + tasks individually. */
#ifndef CANCASE_IDLE_MIN
#define CANCASE_IDLE_MIN 0
#endif
#define CANCASE_USB_PACE 2000   /* loop pause in iters (~0.3 ms) */

int main(void)
{
    hal_bootinfo_t boot;
#if CANCASE_IDLE_MIN
    /* Idle identical to bring-up: no hal_init, no CAN init, and —
     * v1.07 finding — NOT A SINGLE write to 0xFFFF8000+ (this is the
     * AT91X40 SYSTEM TIMER, not a watchdog! The bring-up FW
     * explicitly NEVER wrote to it: "never written by us").
     * Our hal_wdt_disarm/arm_kick corrupted ST_CR/ST_PIMR. */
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

    /* v1.06 open item: log boot.watchdog_was_armed (boot code leaves the WD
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
     * reset during init (measured: boot code answered after the first boot).
     * Arming here guards exactly the superloop; hangs during init stay
     * silent (no WD), hangs in the loop reset to the boot code. */
    /* v1.07 WD-DISCRIMINATOR: hal_wdt_kick writes the 16-B key 0xC071,
     * the original bring-up firmware used the 32-B 0xA5000001 restart write. If the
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
