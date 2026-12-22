/* ep0_probe.c, G0'-Liveprobe v2: EP0-Setup-Event unter openfw (siehe ep0_probe.h).
 *
 * NUR mit -DCANCASE_EP0_PROBE bauen. RAM-only + FPGA-Fenster-READS (Stage 1);
 * die einzigen Writes sind (a) die OEM-Mailbox-Op 14 an [FPGA+0x58] (Fetch)
 * und (b) der OEM-W1C-Clear an [FPGA+0x30] (0x30aec-Semantik, fw.dis).
 * Kein SJA-, Watchdog-, PIO- oder ctx-Zugriff.
 *
 * v2-Grund (Erstlauf 2026-12-19): Bit 0x100 latched seit Boot (0x3106
 * statisch), weil openfw das Setup-Event nie konsumiert — neue Setups
 * konnten nicht als 0->1-Flanke sichtbar werden. Neu:
 *   mode 2 = MANUAL-FETCH jetzt (liesst das haengende Setup + Bytes)
 *   mode 3 = W1C-Clear 0x0100 an [FPGA+0x30] (Setup-Bit freimachen)
 *
 * v4-Grund (Stage-2-Lauf 10:22): fcnt blieb 0 — fw.dis-Recheck ergab,
 * dass das OEM-Rezept ZWEI Mailbox-Schritte hat (14, dann 32) plus
 * W1C 0x1234 dazwischen (0x2e868..0x2e87c) und die Setup-Bytes aus
 * [FPGA+0x40] kommen (0x30e00: r2=0x2000040). do_fetch jetzt OEM-getreu.
 *
 * v5 (2026-12-20): MINI-EP0-RESPONDER — Livebeweis des Antwortpfads.
 * fw.dis 0x2db74 (IN-Datenstage) / 0x2db08+0x2db40 (Stall):
 *   mode 4 = naechstes Setup mit 8-Byte-Testmuster IN beantworten
 *   mode 5 = naechstes Setup mit STALL beantworten
 * Einmal pro Arming (one-shot), feuert an der 0->1-Flanke im Poll.
 *
 * v5.4 (2026-12-20, Gegencheck-Resultat): STROBE-ADRESSE KORRIGIERT.
 * Der OEM-Commit-Strobe ist [FPGA+0x1e] := 0x1234 (Helper 0x30d08,
 * 0x30bfc/0x30c40 — alle Strobes = 0x1200+0x34 = 0x1234), NICHT
 * [FPGA+0x30]! v5.1-v5.3 schrieben 0x1234 an [0x30] (Event-W1C) —
 * nachweislich ein No-Op: Bits 2/12 (0x3106) blieben trotz 0x1234
 * stehen. Der Fetch lief trotzdem (Mailbox-[0x58]-Writes committen
 * offenbar autonom), aber die IN-Daten ([0x38]/[0x40]/[0x50]) wurden
 * nie gelatcht. Zusaetzlich fehlte der Strobe NACH den Daten-HWs
 * (OEM 0x2db00), und der Responder W1C-t das Setup-Bit nie (OEM tut
 * es ERST (0x2e834), vor dem Fetch). Neu:
 *   - strobe() = [FPGA+0x1e]:=0x1234 nach JEDEM Registerwrite,
 *     OEM-exakt in do_fetch/do_ep0_in_tx/do_ep0_stall/do_clear_setup
 *   - Responder: erst do_clear_setup() (OEM 0x2e834), dann Fetch/Antwort
 *   - Reply [32..39]: s_answers/s_stalls (Diagnose: lief das Rezept?)
 *
 * v5.5 (2026-12-20, v5.4-Resultat "ROT, ABER REZEPT GELIEFEN"): EP0-RE-ARM.
 * v5.4 bewies: FW-Deck OK (answers=1, fetch_fcnt=8, [0x50]:=4 vom Engine
 * konsumiert: mb50-nachher=0, NEU ev_lo-Bit 11=0x800), aber der Engine
 * lieferte keine IN-Daten (3x Host-Timeout). Hauptverdacht: Der OEM
 * unterhaelt die EP0-Arm-Register ueber den Bit-1-Handler (0x2e618-0x2e7f4)
 * inkl. 0x30648-Gesamtflush (0x306ac-0x30a58) — unsere FW hat das NIE
 * getan (Bit 1 haengt seit Boot in 0x3006!). Insbesondere [0x08]
 * (Slot-Pointer, wird im Flush JEDEM Slot genullt) und [0x18]/[0x20]/
 * [0xb0] sind bei uns ungewartet. Neu: do_ep0_rearm() = Bit-1-Handler-
 * Replication (nur FPGA-Teile; ctx-/System-Ops des OEM entfallen):
 *   mode 4 = RE-ARM + Responder IN, mode 5 = RE-ARM + Responder Stall,
 *   mode 6 = RE-ARM only. Reply erweitert auf 80 B: [64..79] Post-ReArm-
 *   Diagnose (ev_lo/ev_hi/[0x08]/[0x18]/[0x20]/[0xb0], rearms, step).
 *
 * v5.6 (2026-12-20, nach dem 14:24-Wedge): REARM-SCHLUESSEL GEFUNDEN.
 * v5.5-Lauf: --rearm (mode 6) wedgte das Geraet: 0x53 still, danach
 * Bulk-EIO (EP0-Attach lebte noch). fw.dis-Nacharbeit: Der OEM ruft NACH
 * [0x00]:=0x80 (0x2e7e8) bl 0x30f40(0) — und dort via 0x2b5f0 zwei
 * FENSTER-WRITES, die v5.5 als "System-Ebene, kein FPGA-Effekt" falsch
 * eingeschaetzt ausgelassen hatte:
 *   [FPGA+0x06] := 15                      (0x2b608)
 *   [FPGA+0x00] := (rd16 & 0x33E) | 0x400  (0x2b620, Trigger-Bit 10)
 *   [FPGA+0x00] := (rd16 & 0x33E)          (Tail 0x28a44, Steady-State)
 * KEINE Strobes in diesem Teil (OEM macht keine). Ohne ihn blieb der
 * Engine in [0x00]=0x80 haengen (0x400-Trigger + [0x06]:=15 fehlten)
 * = der Wedge. Weiterhin bewusst entfallen (verifiziert 2026-12-20):
 * VIC-Teil von 0x30f40 (0xFFFF8000-Regs 0x2340/0x3700/0xC071 — fuer
 * uns unbekanntes System-Register, unsere FW nutzt es nicht, Engine
 * laeuft polling); ctx-Ops (0x2dc48 + 0x2f510 = NUR RAM-Zugriffe,
 * str-Pruefung im Disassembly); bedingter W1C 0x20 (0x2e80c, nur bei
 * Event-Bit 5, bei uns 0). NEU mode 16..24 (0x10+N): ReArm nur bis
 * Schritt N (Bisektion ohne Neubau; antwortet das Geraet danach,
 * ueberlebt Schritt N).
 */
#ifdef CANCASE_EP0_PROBE

#include "cancase/ep0_probe.h"
#include "cancase/board_hal.h"

/* ---- FPGA-Fenster-Offsets (EP0_BEFUND.md, FINDINGS 9.53 erweitert) ----- */
#define SYS_EV_LO    (FPGA_WINDOW + 0x30u)  /* Eventwort lo (16 Bit, W1C)  */
#define SYS_EV_HI    (FPGA_WINDOW + 0x34u)  /* Eventwort hi (16 Bit, W1C)  */
#define SYS_FCNT     (FPGA_WINDOW + 0x38u)  /* FIFO-Bytecount (Setup: 8)   */
#define SYS_STAT50   (FPGA_WINDOW + 0x50u)  /* Status/Mailbox-Antwort (5)  */
#define SYS_MB58     (FPGA_WINDOW + 0x58u)  /* Mailbox-Befehl (14=Setup)   */
#define SYS_FIFO00   (FPGA_WINDOW + 0x00u)  /* v5.6: Schreibzugriff NUR im
                                               ReArm (0x80 transient, dann
                                               OEM-Fixup 0x33E|0x400/0x33E) */
#define SYS_CTRL10   (FPGA_WINDOW + 0x10u)  /* Steuerreg (OEM pulst Bit 3) */
#define SYS_STAT28   (FPGA_WINDOW + 0x28u)  /* Status/Handshake (Bit-0x2-Ev) */
#define SYS_DATAE8   (FPGA_WINDOW + 0xe8u)  /* Datenreg im Bit-0x2-Pfad     */
#define SYS_FIFO40   (FPGA_WINDOW + 0x40u)  /* FIFO-Kandidat B (Bulk-OUT)   */

/* v5.5: zusaetzliche Arm-Register (Bit-1-Handler, fw.dis 0x2e618-0x2e7f4
 * + 0x30648-Flush 0x306ac-0x30a58) */
#define SYS_REG08    (FPGA_WINDOW + 0x08u)  /* Slot-Pointer (Flush: :=0 je Slot) */
#define SYS_REG18    (FPGA_WINDOW + 0x18u)  /* EP-Config, ReArm := 0x89 */
#define SYS_REG20    (FPGA_WINDOW + 0x20u)  /* EP-Config, ReArm := 0x54 */
#define SYS_REG24    (FPGA_WINDOW + 0x24u)  /* ReArm (gate-Zweig) := 0 */
#define SYS_REG2C    (FPGA_WINDOW + 0x2cu)  /* ReArm := 0 (Flush: &= 0xFC00) */
#define SYS_IDE0     (FPGA_WINDOW + 0xe0u)  /* v6.20 m38: FPGA-ID lo (read-only) */
#define SYS_IDE4     (FPGA_WINDOW + 0xe4u)  /* v6.20 m38: FPGA-ID hi (read-only) */
#define SYS_REG108   (FPGA_WINDOW + 0x108u) /* ReArm := 0 */
#define SYS_REGB0    (FPGA_WINDOW + 0xb0u)  /* ReArm := 14 */
#define SYS_REG06    (FPGA_WINDOW + 0x06u)  /* v5.6: ReArm-Abschluss := 15
                                               (OEM 0x2b5f0/0x2b608) */

#define EV_SETUP_BIT 0x100u                /* kombiniertes Eventwort (lo|hi<<16) */
#define EP0_PROBE_VERSION 42u               /* v6.39: m58 — BOOT-INIT ZUR INIT-ZEIT:
                                            m57 (00:16) BEWIES: Die exakte Boot-Init
                                            am Setup-Edge HAELT nachweislich
                                            (Readback 0x6109/0/0/0x0D21 — Low-Byte
                                            9 exakt, Status 0x6100 engine-eigen,
                                            [0x2c]:=0 erstmals gehalten), bleibt
                                            aber STUMM (kein 0x400/0x20/0x800 in
                                            17 Proben). m58 testet das letzte
                                            offene Glied — das TIMING: Sequenz
                                            in gs_init_config VOR jeglichem
                                            Host-Transfer. Arm var 46 = NUR
                                            Readbacks (hielt die Init bis zum
                                            OUT-Setup?) + Standard-Schwanz,
                                            Handler var 45-Zweig gilt 45||46.
                                            Vorige: v6.38: m57 — BOOT-INIT-EXAKT
                                            (bc_full-Decode 0x10032c4): m56
                                            stumm, ABER der Boot-Pump
                                            (0x10033b0) bewies die VOLLE
                                            EP0-OUT-Maschinerie im Boot
                                            (0x400-Event -> 0x1004424 mit
                                            fetch(0)/Slot 0/fcnt/Op16,
                                            Setup-Event 0x800, Engine-Init
                                            [0x18]:=9 / [0x2c]:=0). m57
                                            legt die BOOT-INIT-SEQUENZ
                                            EXAKT an der Arm-Stelle an:
                                            [0x18]:=9 (EXAKT — m56 testete
                                            0x89 = 9|0x80), [0x108]:=0,
                                            [0x28]:=0x0D21, [0x2c]:=0 (NIE
                                            getestet!), [0x20]:=0,
                                            [0x58]:=0 (MB-clear),
                                            [0x00]:=0x80, [0xb0]:=0xC —
                                            OHNE die RAM-FW-Zusaetze
                                            [0x08]/[0x10]/[0x38] aus m55/
                                            m56. Handler var 45 = 0x400/
                                            0x20/0x800-Observer, W1C an
                                            [0x30] (KORREKTUR: 0x400 ist
                                            [0x30]-Bit10, nicht [0x34]) +
                                            Op16-Completion + 0x1000-S0-
                                            Kette Cap 3. Vorige: v6.36:
                                            m56 — LETZTER WURF
                                            (NEU var 44 = Mode 61): m55
                                            (Boot-Profil idle) war STUMM
                                            (110, kein 0x400/0x20, Kurve
                                            flach). m56 addiert die letzten
                                            Boot-Deltas + Commit:
                                            [0x18]:=0x89 (Boot-EP-Config),
                                            [0x38]:=4 (exakte wLen statt
                                            Bootcode-8), Op16-COMMIT am
                                            Arm-Ende (0x39f0-Muster: fetch
                                            + Slot 0 + [0x50]:=16 — evtl.
                                            latcht die Engine die Konfig
                                            erst per Op). Handler = var 43
                                            (0x400/0x20-Observer + Op16 +
                                            0x1000-S0-Kette). STUMM/110 =
                                            Engine-Grenze ENDGUELTIG.
                                            Vorige: v6.35: m55 — BOOT-PROFIL-
                                            IDLE-ARM (NEU var 43 = Mode
                                            60): Decode 23:38 bewies,
                                            der OEM-Breq-1-Pfad (0x2f1c0)
                                            ruestet KEIN EP0-OUT-Arming
                                            (ctx[0]:=0x200 = Payload via
                                            Bulk) — NAK ist OEM-by-
                                            design. m55 setzt das BOOT-
                                            Engine-Profil (0x39f0-Decode)
                                            zur ARM-ZEIT (idle) und
                                            beobachtet die Boot-Daten-
                                            Events 0x400/0x20 (Bootcode
                                            0x4424) mit Op16-Completion.
                                            Vorige: v6.34: m54 — NEU var 42
                                            (Mode 59) = m48-Kette mit
                                            SLOT 2 (bewiesen wedge-frei)
                                            fuer LIVE-Beobachtung des
                                            Slot-2-Counts per py-Poller
                                            WAHREND des Transfers; Arm
                                            identisch 38/39/41. Vorige:
                                            v6.33: m53 — C funktional
                                            UNVERAENDERT (var 41, Mode 58
                                            wie m52), NUR Versions-Bump
                                            36->37 als Guard gegen Stale-
                                            Image; das NEUE ist PY-seitig
                                            (Poll-Serie waehrend des
                                            Transfers). Vorige: v6.32: m52
                                            (var 41, Mode 58
                                            = m48-Kette mit SLOT 0 statt 2)
                                            — m51: Deferred-Pop zu spaet
                                            (fcnt 8->0 bis P2, Pop las np=0
                                            NICHTS lesen) + fifo40-Reply-
                                            Feld = RAM-Cache, nicht live! */
#define MB_SETUP_FETCH 14u                 /* OEM-Mailbox-Op, fw.dis 0x2e870 */
#define SYS_STROBE1E (FPGA_WINDOW + 0x1eu) /* OEM-Commit-Strobe: [w1c+0x1e]:=
                                              0x1234 (0x30d08/0x30bfc/0x30c40;
                                              w1c-Blockptr = [ctx+0x1c44] =
                                              [0x3c914] = FPGA-Fensterbasis) */

static uint16_t rd16(uint32_t a) {
    return *(volatile uint16_t *)(uintptr_t)a;
}

static void w16(uint32_t a, uint16_t v) {
    *(volatile uint16_t *)(uintptr_t)a = v;
}

/* OEM-Commit-Strobe (v5.4): nach JEDEM Registerwrite des EP0-Protokolls.
 * Beleg fw.dis: 0x2e884 ([0x58]:=32 -> strobe), 0x2dbbc ([0x38]:=len ->
 * strobe), 0x2db00 (Daten-HWs -> strobe), 0x2dbdc ([0x50]:=4 -> strobe),
 * 0x2db2c ([0x50]:=1 -> strobe), 0x30b04/0x30b20 (W1C -> strobe). */
static void strobe(void) {
    w16(SYS_STROBE1E, (uint16_t)0x1234u);
}

/* v6.22 m41 (CLI-R4): Der OEM committet via [B+0x1e]:=0x1234 mit
 * MUTABLEM B = *(ctx+0x1c44); vier exakte Matches belegen B =
 * 0x04000000 (ENGINE_BASE, s. board_hal.h:12-15) waehrend
 * Engine-Ops. Unsere Strobes gingen bisher fix ans Config-
 * Fenster 0x0200001e. strobe_eng() schreibt den Commit-Strobe
 * ins ENGINE-Fenster 0x0400001e (OEM-legaler Write, identischer
 * Offset). Nur der Arm (var 31) nutzt strobe_eng(); alle anderen
 * Pfade (IN-Antwort, Fetch, W1C — bewiesen funktionierend)
 * bleiben am Config-Fenster-Strobe.                                */
#define SYS_STROBE_ENG (0x04000000u + 0x1eu)
static void strobe_eng(void) {
    w16(SYS_STROBE_ENG, (uint16_t)0x1234u);
}

/* v6.23 m42: 0x2b5f0-ENGINE-DOORBELL (fw.dis 22896-22912, instruktions-
 * genau): B = *(ctx+0x1c44) = 0x04000000 (ENGINE_BASE). Sequenz:
 *   [B+6] := 15        (E6 DIRECT, kein RMW — loescht die Transceiver-
 *                       Bits 0x10<<ch, s. board_hal.c hal_transceiver_
 *                       enable/disable => Transceiver STANDBY, CAN-SAFE)
 *   v = [B+0]; [B+0] := (v & 0x33E) | 0x400; [B+0] := (v & 0x33E)
 *                       (E0-Doorbell-Puls Bit 0x400, OEM-RMW-Maske)
 * Dann Return (0x161b0: mov r0,#0; bx lr) — KEINE Folgeschritte.
 * Der OEM ruft das im breq-2-Pfad VOR dem Arm (0x30f54: bl 0x2b5f0).
 * Aufrufer-Review: board_hal.h:12-15 (E6 = Transceiver-Lid, RMW-only
 * beim OEM-Poll, hier OEM-exakter Direktwrite wie 0x2b608), E0 =
 * Doorbell-Bank (hal_doorbell_channel nutzt 0x33E-Maske).            */
static void eng_doorbell_2b5f0(void) {
    uint16_t v;
    w16(0x04000000u + 0x6u, (uint16_t)15u);
    v = rd16(0x04000000u + 0x0u);
    w16(0x04000000u + 0x0u, (uint16_t)((v & 0x33Eu) | 0x400u));
    w16(0x04000000u + 0x0u, (uint16_t)(v & 0x33Eu));
}

/* ---- Logring: 8 Snapshots, nur bei Eventwort-Aenderung ------------------ */
typedef struct {
    uint16_t ev_lo, ev_hi;    /* Eventwort beim Wechsel                     */
    uint16_t fcnt;            /* [SYS+0x38] beim Wechsel                    */
    uint16_t mb50;            /* [SYS+0x50] beim Wechsel                    */
    uint32_t seq;            /* poll-Ticks seit Boot                       */
    uint32_t setup_edge;      /* 1, wenn dieser Wechsel eine 0->1-Flanke
                                 von Bit 0x100 war                          */
} probe_snap_t;
#define SNAP_N 8u
static probe_snap_t s_snap[SNAP_N];
static volatile uint8_t s_head;             /* naechster Schreibindex       */

/* ---- Zaehler / letzte Werte --------------------------------------------- */
static uint32_t s_seq;            /* poll-Ticks gesamt                     */
static uint32_t s_ev_changes;     /* Eventwort-Aenderungen gesamt          */
static uint32_t s_setup_seen;     /* 0->1-Flanken von Bit 0x100 gesamt     */
static uint32_t s_last_comb;      /* letztes kombiniertes Eventwort        */
static uint8_t  s_stage2;         /* Runtime-Opt-in (mode 1)               */
static uint8_t  s_fetches;        /* ausgefuehrte Mailbox-14-Ops           */
static uint16_t s_fetch_fcnt;     /* [SYS+0x38] beim letzten Fetch         */
static uint16_t s_fetch_aux[8];   /* v5.3: [0x00],[0x10],[0x28],[0xe8]      */
static uint16_t s_fetch_fifo40[8];/* 8 Halfwords [SYS+0x40] beim Fetch     */
static uint8_t  s_clears;         /* ausgefuehrte W1C-Clears (mode 3)     */

static void snap_take(uint32_t setup_edge) {
    probe_snap_t *s = &s_snap[s_head];
    s->ev_lo = rd16(SYS_EV_LO);
    s->ev_hi = rd16(SYS_EV_HI);
    s->fcnt  = rd16(SYS_FCNT);
    s->mb50  = rd16(SYS_STAT50);
    s->seq   = s_seq;
    s->setup_edge = setup_edge;
    s_head = (uint8_t)((s_head + 1u) % SNAP_N);
}

/* OEM-Rezept v5.4 (fw.dis 0x2e868..0x2e8a8, OEM-exakt inkl. Strobes):
 *   [FPGA+0x58] := 14           (0x2e870)
 *   STROBE [FPGA+0x1e] := 0x1234 (0x2e874 via 0x30d08)
 *   [FPGA+0x58] := 32 (0x20)    (0x2e87c)
 *   STROBE                      (0x2e884)
 *   fcnt = [FPGA+0x38]          (0x2e88c; OEM cmp #8)
 *   STROBE                      (0x2e898)
 *   4 Halbwoerter aus [FPGA+0x40] = 8 Setup-Bytes (0x2d980 via 0x30e00:
 *     r2 = 0x2000040; je HW = 2 Bytes LE).
 * v5.3-Fehler: Strobes gingen an [0x30] (Event-W1C, No-Op) statt [0x1e]. */
static void do_fetch(void) {
    uint32_t i;
    w16(SYS_MB58, (uint16_t)MB_SETUP_FETCH);
    strobe();
    w16(SYS_MB58, (uint16_t)32u);
    strobe();
    s_fetch_fcnt = rd16(SYS_FCNT);
    strobe();
    s_fetch_aux[0] = rd16(SYS_FIFO00);
    s_fetch_aux[1] = rd16(SYS_CTRL10);
    s_fetch_aux[2] = rd16(SYS_STAT28);
    s_fetch_aux[3] = rd16(SYS_DATAE8);
    for (i = 0; i < 8u; i++)
        s_fetch_fifo40[i] = rd16(SYS_FIFO40);
    s_fetches++;
}

/* ---- v5.4: Antwortpfad-Rezepte OEM-exakt (fw.dis) -------------------------
 * EP0-IN-Datenstage (OEM 0x2db74 + 0x2da40 + 0x30e00):
 *   [0x58]:=14, STROBE, [0x58]:=1, STROBE, [FPGA+0x38]:=len, STROBE,
 *   len Bytes als Halbwoerter in [FPGA+0x40] SCHREIBEN (0x2da40-Loop,
 *   je HW 2 Bytes LE, KEIN Strobe dazwischen), EIN STROBE nach allen
 *   Daten (0x2db00), [FPGA+0x50]:=4, STROBE.
 *   OEM gated [0x50]:=4 auf [ctx+0x30]!=0; das Gate war live gesetzt
 *   (Beweis: [0x28]=0xBDA1 -> 0xda1-Zweig, OEM 0x2e6d4-0x2e6e8) —
 *   wir schreiben 4 also bedingungslos aequivalent.
 * Stall (OEM 0x2db08 mit r0=1 via 0x2db40):
 *   [0x58]:=14, STROBE, [0x58]:=1, STROBE, [FPGA+0x50]:=1, STROBE.
 * v5.9-ERGÄNZUNG (nach 15:17-Resultat "ROT, ABER REZEPT GELIEFERT"): Der OEM
 * ruft 0x2db08 NIE nackt. Jede Response-Op im Setup-Dispatcher (Erfolg UND
 * Stall, z. B. 0x2f094/0x2f0b0) beginnt mit 0x30c5c:
 *   [FPGA+0x00] := 0x80 (Slot 0 | Trigger-Bit 7), STROBE
 * (0x30c5c: strh r0,[0x2000000]; strobe via 0x30c1c; r0:=1 danach). Der
 * Trigger markiert dem Engine den bearbeiteten Slot. Ohne ihn blieb der
 * Status-Stage-Handshake unseres Nulllängen-OUT auf NAK (3x Errno 110),
 * obwohl 14/1/[0x50]:=1 geliefert war (stalls=1). v5.9: Trigger VOR dem
 * Rezept (OEM-Reihenfolge), nur in do_ep0_stall — do_ep0_in_tx bleibt
 * unangetastet (15:14: GRÜN ohne Trigger, keine Regression).
 * ACHTUNG [0x00]-Lehre: v5.3 wedgte durch [0x00]:=1 (Bit 7 geloescht!).
 * OEM schreibt IMMER slot|0x80; wir schreiben exakt 0x80 (Slot 0).
 * v5.3-Fehler: Strobes an [0x30] (No-Op) statt [0x1e]; dem IN-Rezept
 * fehlte zusaetzlich der Strobe NACH den Daten-HWs vor [0x50]:=4.
 * ------------------------------------------------------------------------ */
#define SYS_CTRL00  (FPGA_WINDOW + 0x00u)  /* Engine-Trigger/Status.
                                              Lesen: Status. Schreiben:
                                              OEM 0x30c5c setzt
                                              [0x00]:=slot|0x80 vor JEDER
                                              Response-Op (Erfolg UND
                                              Stall). Bit 7 (Trigger) muss
                                              beim Schreiben SET bleiben —
                                              v5.3 wedgte mit [0x00]:=1
                                              (Bit 7 geloescht, EIO). */

static uint8_t  s_responder;               /* 0=aus, 1=IN-Antwort, 2=Stall */
static uint16_t s_answers;                 /* ausgefuehrte Antworten       */
static uint16_t s_stalls;                  /* ausgefuehrte Stalls          */

static void do_ep0_in_tx(const uint8_t *data, uint16_t len) {
    uint32_t i;
    w16(SYS_MB58, (uint16_t)MB_SETUP_FETCH);         /* 14, OEM 0x2db94     */
    strobe();
    w16(SYS_MB58, (uint16_t)1u);                     /* OEM 0x2dba8: [0x58]:=1
                                                       (r3=0x2000058 per
                                                       Writeback, NICHT +0x00) */
    strobe();
    w16(SYS_FCNT, len);                              /* OEM 0x2dbb4         */
    strobe();
    for (i = 0; i < ((uint32_t)len >> 1); i++)       /* je HW 2 Bytes LE    */
        w16(SYS_FIFO40, (uint16_t)((uint16_t)data[2u * i] |
                                   ((uint16_t)data[(2u * i) + 1u] << 8)));
    if (len & 1u)                                    /* OEM 0x2dadc-Tail    */
        w16(SYS_FIFO40, (uint16_t)data[len - 1u]);
    strobe();                                        /* OEM 0x2db00: Commit
                                                       NACH allen Daten     */
    w16(SYS_STAT50, (uint16_t)4u);                   /* Antwort-Op 4        */
    strobe();
    s_answers++;
}

static void do_ep0_stall(void) {
    /* v5.9: OEM 0x30c5c-Trigger VOR der Rezept-Op (0x2f094-Reihenfolge):
     * [0x00]:=0x80 = Slot 0 + Trigger-Bit 7. Der 15:17-Lauf lieferte das
     * Rezept (stalls=1), aber der Status-Stage blieb NAK, weil der Engine
     * den Slot-Trigger nie sah. Bit 7 MUSS gesetzt bleiben (v5.3-Lektion). */
    w16(SYS_CTRL00, (uint16_t)0x0080u);              /* OEM 0x30c5c (r0=0x80)*/
    strobe();
    w16(SYS_MB58, (uint16_t)MB_SETUP_FETCH);         /* 14                  */
    strobe();
    w16(SYS_MB58, (uint16_t)1u);                     /* OEM 0x2db64 (r0=1)  */
    strobe();
    w16(SYS_STAT50, (uint16_t)1u);                   /* Antwort-Op 1        */
    strobe();
    s_stalls++;
}

static void do_clear_setup(void);   /* v6.0: Forward (Dispatcher frueher) */

/* ==========================================================================
 * v6.0: gs_usb-EP0-DISPATCHER (Pfad B-NEU, Stock-gs_usb ohne Fork)
 * --------------------------------------------------------------------------
 * Baut AUSSCHLIESSLICH auf der live bewiesenen Kette auf (G0', 15:14/15:27):
 *   Setup-Fetch 14 (8 B via [0x38]/[0x40]), W1C-Disziplin (0x30/0x34),
 *   Commit-Strobe [0x1e]:=0x1234, IN-Rezept 0x2db74 ([0x38]:=len, Daten an
 *   [0x40], [0x50]:=4), IN-Prime auf 0x800-Flanke (0x2f2b0). KEIN ReArm
 *   (als Engine-Teardown bewiesen), KEIN Stall (geparkt: wirkt nur im
 *   OEM-IRQ-Kontext — unbekannte Breqs bleiben NAK, Host-seitig Timeout).
 * Mode 7 (0x53): Dispatcher DAUERSCHARF (nicht one-shot). Jedes Setup:
 *   do_clear_setup → do_fetch (Setup liegt in s_fetch_fifo40) → Dispatch.
 * Layouts: gs_usb-Referenz (candle-usb/candleLight_fw, Little-Endian),
 *   MODERN mit 'feature' als erstem u32 in bt_const (Mainline-Treiber
 *   seit ~5.14; VOR Treiber-Binding gegen lokales drivers/net/can/usb/
 *   gs_usb.c gegenpruefen!). Feature=0 (kein FD, kein BERR-Flag).
 * OUT-Breqs (HOST_FORMAT/BITTIMING/MODE/BERR/SET_FILTER): Daten-Lesen am
 *   EP0-OUT ist UNBEWIESEN — v6.0 quittiert nur den Status-Stage mit ZLP
 *   (do_ep0_in_tx leer, len=0 = [0x38]:=0, [0x50]:=4). Host-ACK = Beweis,
 *   dass ZLP-Status funktioniert; Daten-Decode folgt in v6.1.
 * ======================================================================== */
static uint8_t  s_in_armed;         /* v5.8: IN-Prime scharf (0x2f2b0);    *
                                       * v6.0: hier deklariert, weil der    *
                                       * Dispatcher (s.u.) es setzt.        */
static uint8_t  s_gs_armed;        /* mode 7: Dispatcher dauer-scharf      */
static uint16_t s_gs_dispatched;   /* beantwortete Setups (IN-Data)        */
static uint16_t s_gs_zlp;          /* OUT-Breqs mit ZLP-Status             */
static uint16_t s_gs_unknown;      /* unbeantwortete Setups (NAK)          */
static uint8_t  s_gs_last_bm;
static uint8_t  s_gs_last_breq;
static uint16_t s_gs_last_wlen;
static uint8_t  s_gs_last_action;   /* 1=IN-Data, 2=ZLP, 3=unbekannt       */
static uint8_t  s_gs_out_mode;     /* v6.1: 0=v6.0-sofort, 1=passiv(mode 8), 2=OEM-Mimik(mode 9) */
static uint8_t  s_gs_out_pend;    /* v6.1: OUT-Transfer wartet auf Data-Stage   */
static uint8_t  s_gs_out_state;   /* v6.1: 0=nix 1=pend 4=RAM-Basis ungueltig   */
static uint8_t  s_gs_out_armed;   /* v6.2: OUT-Data-Stage scharf (Bootcode-Arming) */
static uint8_t  s_gs_out_var;    /* v6.3: 0=v6.2-voll 1=ohne Op2 2=nur Op2        */
static uint8_t  s_gs_out_seen;    /* v6.2: OUT-Datenpaket angekommen (Bit 0x20)    */
static uint16_t s_gs_out_wlen;    /* v6.2: erwartete OUT-Laenge                    */
static uint8_t  s_gs_out_data[4]; /* v6.2: die ersten 4 empfangenen Bytes          */
static uint16_t s_gs_out_fcnt;   /* v6.8: [0x38] beim OUT-Daten-Fetch (var 11..14) */
static uint8_t  s_m44_runs;     /* v6.25 m44: 0x1000-Service-Laeufe pro Arm (Cap 3) */
static uint16_t s_gs_cfg08_s0;   /* v6.14 m30: [0x08]-Readback Slot 0 (Soll 0x40)  */
static uint16_t s_gs_cfg10_s0;   /* v6.14 m30: [0x10]-Readback Slot 0 (Soll 8)     */
static uint16_t s_gs_cfg08_s1;   /* v6.14 m30: [0x08]-Readback Slot 1 (Soll 0x40)  */
static uint16_t s_gs_cfg10_s1;   /* v6.14 m30: [0x10]-Readback Slot 1 (Soll 8)     */
static uint32_t s_m35_ctx;       /* v6.19 m35: Bootcode-ctx-Pointer *(0xa310)      */
static uint16_t s_m38_reg18;     /* v6.20 m38: [0x18]-Readback nach :=9 (Soll 9)   */
static uint16_t s_m38_reg2c;     /* v6.20 m38: [0x2c]-Readback nach :=0 (Soll 0)   */
static uint16_t s_m38_id_e0;     /* v6.20 m38: FPGA-ID lo [0xe0] (read-only)       */
static uint16_t s_m38_id_e4;     /* v6.20 m38: FPGA-ID hi [0xe4] (read-only)       */
static uint16_t s_m39_reg20;     /* v6.21 m39: [0x20]-Readback nach :=0x54 (Soll)  */
static uint16_t s_m39_reg28;     /* v6.21 m39: [0x28]-Readback nach :=0x0DA1 (Soll) */
static uint32_t s_m35_rb;        /* v6.19 m35: Readback [ctx_bc+0x60] (== wlen?)   */
static uint16_t s_gs_cfg28;      /* v6.16 m32: [0x28]-Readback nach 0x0D21-Write   */
static uint16_t s_gs_cfg20;      /* v6.17 m33: [0x20]-Readback nach 0-Write        */

/* v6.2 BOOTCODE-BEWEIS (Bootcode-Analyse (bewiesene Datei-Offsets), Disas file-Offsets):
 *  - Der BOOTCODE (XIP im NOR) ist der LIVE USB-Stack; openfw laeuft als
 *    Payload auf seinem Transport (BC_SEND 0x010146D8 / BC_RECV 0x0101491C).
 *    Die Haupt-FW-EP0-Handler laufen UNTER openfw NICHT -> 0x38470-RAM
 *    meaningless (v6.1: eng h=ffff live bewiesen).
 *  - Setup-Handler file 0x3cfc: ctx=*(0xa310); [ctx+0x58]:=7;
 *    Helper 0x4970(r0): [0x02000058]:=14 + W1C r0 an [0x02000030];
 *    FIFO-Reader 0x5954(dst,n): n Halbwoerter aus [0x02000040] lesen.
 *  - Vendor-OUT-Pfad file 0x4314 (bm&0x60==0x40), breq==1 (funktionierender
 *    xlcmd-Transport!): wVal->[ctx+0x64]; Helper(1); [0x02000050]:=2;
 *    [0x0000AD40]:=5.  breq!=1,2: [0x50]:=1 (NAK/Timeout live, kein EPIPE).
 *  - Daten-Empfang: Event-Bit 0x20; Bit-0x20-Handler file 0x3c20 setzt
 *    ctx-State 7/1/1/0/21, re-armt Fetch 14, W1C 0x20.
 *  Daraus: EP0-OUT-Data-Stage-Arming ist REIN Register-Level:
 *    [0x58]:=14, W1C 1 an [0x30], [0x50]:=2. Kein ctx/RAM noetig!
 */
static void gs_arm_out_stage(uint8_t variant, uint16_t wlen) {
    /* v6.2: Bootcode file 0x4360-0x4384 exakt; v6.3-Bisektion nach EPIPE
     * (15:57, ERSTER STALL am Host ueberhaupt): Variante 0 = v6.2-voll,
     * 1 = NUR Fetch-Arm 14 + W1C 1 (Op 2 weggelassen — Hypothese: Op 2
     * ist IN-Prime/Status-ZLP und STALLt in der OUT-Datenphase), 2 =
     * NUR Op 2. Der Bootcode ruft Op 2 im breq-1-Pfad mit wLength=0
     * (Status-Stage-Prime), nicht in einer OUT-Datenphase.
     * v6.4 (fw.dis Haupt-FW dekodiert, file-Offsets!): OEM-breq-1:
     * X[17]:=wval, X[11]:=0x200, dann A = ZLP-Status-Rezept 0x30dd8
     * (14, [0x58]:=1, Op2) und B = 0x2f2b0 (W1C 0x800, 14, [0x58]:=0,
     * Op2), BEIDES am Setup. Bit-0x20-Handler (0x2e7fc) danach NUR
     * W1C 0x20 + RAM-State. Varianten 3=A, 4=A+B, 5=B.               */
    /* v6.2/v6.3-Varianten 0..2 (bewiesen: 0=EPIPE, 1=110) */
    if (variant == 0u) {
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u); strobe();
        w16(SYS_EV_HI, (uint16_t)0u); strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 1u) {
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u); strobe();
        w16(SYS_EV_HI, (uint16_t)0u); strobe();
    } else if (variant == 2u) {
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 3u) {
        /* v6.4 A: OEM-ZLP-Status-Rezept (fw 0x30dd8->0x2dbe4(1)):
         * [0x58]:=14, [0x58]:=1, [0x50]:=2 — DAS fehlende [0x58]:=1
         * (statt W1C 1) unterscheidet uns vom EPIPE-mode-9!          */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 4u) {
        /* v6.4 A+B: VOLLER OEM-breq-1-Pfad (fw 0x2f1ec-0x2f2b8):
         * A (14, [0x58]:=1, Op2) dann B (W1C 0x800, 14, [0x58]:=0, Op2) */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
        w16(SYS_EV_LO, (uint16_t)0x0800u); strobe();   /* W1C 0x800    */
        w16(SYS_EV_HI, (uint16_t)0u);        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 5u) {
        /* v6.4 B only (0x2f2b0-IN-Prime-Block alleine) */
        w16(SYS_EV_LO, (uint16_t)0x0800u); strobe();
        w16(SYS_EV_HI, (uint16_t)0u);        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 6u) {
        /* v6.5 m15: 14, [0x58]:=1, [0x38]:=wlen (KEIN Op).
         * Beweislage 16:15: m12(A)/m14(B) EPIPE, m10(14+W1C1) 110.
         * Mechanismus (16:2x-Decode): Op 2 = IN-Data-Commit, stallt in
         * OUT-Stage. Generisches OEM-Response-Rezept 0x2db74 = 14,
         * [0x58]:=1, [0x38]:=len, Daten, bedingt Op 4. m15 testet, ob
         * allein die wLen-Armierung ([0x38]:=wlen) die 110-NAK loest.  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_FCNT, (uint16_t)wlen); strobe();
    } else if (variant == 7u) {
        /* v6.5 m16: IN-Rezept-Spiegel: 14, [0x58]:=1, [0x38]:=wlen,
         * Op 4 — HAUPTKANDIDAT (Op 4 = generische Data-Stage-Armierung
         * nach Setup-Richtung; 0x2dbc8: bedingt auf ctx[0x30]==0).      */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_FCNT, (uint16_t)wlen); strobe();
        w16(SYS_STAT50, (uint16_t)4u); strobe();
    } else if (variant == 8u) {
        /* v6.5 m17: 14, [0x58]:=1, Op 4 (ohne [0x38]) — isoliert Op 4
         * gegenueber m16, falls m16 EPIPE aber m15 110 bleibt.          */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)4u); strobe();
    } else if (variant == 9u) {
        /* v6.6 m18: OEM-FETCH-PFAD KOMPLETT (Decode 0x2ee6c-0x2f218):
         * NACH dem Fetch macht der OEM einen RMW-Puls an [0x10] Bit 3
         * (clear->strobe->set->strobe, 0x2ee7c-0x2eeb4), ERST DANACH
         * Rezept A (14, [0x58]:=1, Op 2, OEM 0x30dd8 r0=1 -> 0x2dbe4).
         * m12 feuerte A OHNE den Puls = EPIPE. r10 live = 0x0A (Bit 3
         * gesetzt) — Puls: 0x02 -> 0x0A. Status-ZLP bleibt am Setup
         * geprimet (Op 2), Poll macht NUR W1C + FIFO-Lesen.            */
        uint16_t v10;
        v10 = rd16(SYS_CTRL10);
        w16(SYS_CTRL10, (uint16_t)(v10 & (uint16_t)0xFFF7u)); strobe();
        v10 = rd16(SYS_CTRL10);
        w16(SYS_CTRL10, (uint16_t)(v10 | (uint16_t)0x0008u));  strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 10u) {
        /* v6.6 m19: [0x10]-Puls + 14 + W1C 1 (KEIN Op) — trennt, ob der
         * Puls allein die OUT-Annahme bewirkt (falls m18 EPIPE bleibt).
         * Status-ZLP dann im Poll via do_ep0_in_tx(0).                   */
        uint16_t v10;
        v10 = rd16(SYS_CTRL10);
        w16(SYS_CTRL10, (uint16_t)(v10 & (uint16_t)0xFFF7u)); strobe();
        v10 = rd16(SYS_CTRL10);
        w16(SYS_CTRL10, (uint16_t)(v10 | (uint16_t)0x0008u));  strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u); strobe();
        w16(SYS_EV_HI, (uint16_t)0u); strobe();
    } else if (variant == 11u) {
        /* v6.8 m20: BIT-1-HANDLER-SLOT-RESETS AM SETUP (FW-Mode 28).
         * Decode 2026-12-20 (16:4x, fw.dis 0x2e618-0x2e7f8): Der OEM-
         * Bit-1-Handler (= unser ReArm) ist der EP0-Master-Reset und
         * enthaelt als EINZIGES bekanntes Rezept den RESET des Empfangs-
         * slots 0x20 per Op 16: [0x58]:=0, 14, 32, [0x50]:=16 — plus
         * Reset der Slots 0 und 1 (gleiche Ops) und [0x00]:=0x80.
         * Slot-0x20 = EP0-OUT-Empfang (Setup-Fetch 14/32 bewiesen);
         * Slot 2 der Haupt-FW zeigt das OUT-Empfangsmuster (0x2e260ff,
         * Event 0x1000: Fetch 14, [0x00]:=2, fcnt=[0x38], FIFO lesen,
         * Re-Arm Op 16). Systematik: ALLE Op2-Varianten EPIPE, alle
         * Op-freien 110 — Op 16 am Empfangsslot fehlte IMMER.
         * m20 feuert die Slot-Resets OHNE EP-Config/[0x28] (reduziert),
         * dafuer MIT dem Schritt-9-Fixup ([0x06]:=15, [0x00]-0x400-RMW,
         * 0x2b5f0-FPGA-Teil), weil [0x00]:=0x80 allein den 14:24-Wedge
         * lieferte (Bulk tot). Status-ZLP erst im Poll nach Daten.      */
        w16(SYS_REG2C, (uint16_t)0u);                /* 0x2e6fc          */
        strobe();
        w16(SYS_REGB0, (uint16_t)14u);               /* 0x2e714          */
        strobe();
        w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e728          */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e738          */
        strobe();
        w16(SYS_MB58, (uint16_t)32u);                /* 0x2e748: Slot 0x20*/
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e760: RESET    */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e78c          */
        strobe();
        w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e7a0: Slot 0   */
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7ac: RESET    */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e7b8          */
        strobe();
        w16(SYS_MB58, (uint16_t)1u);                 /* 0x2e7c8: Slot 1   */
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7d4: RESET    */
        strobe();
        w16(SYS_FIFO00, (uint16_t)0x80u);            /* 0x2e7e8          */
        strobe();
        w16(SYS_REG06, (uint16_t)15u);               /* Schritt-9-Fixup   */
        {
            uint16_t v00 = rd16(SYS_FIFO00);
            w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
            w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
        }
    } else if (variant == 12u) {
        /* v6.8 m21 (FW-Mode 29): m20 + VORGELAGERTE EP-CONFIG des
         * Bit-1-Handlers (ReArm Schritt 5+6, bewiesen gruen im Mode-6-
         * Lauf): [0x18]:=0x89, [0x108]:=0, [0x20]:=0x54, [0x28]:=0x0DA1,
         * dann Slot-Resets + Fixup wie m20. Beantwortet die Frage, ob
         * die EP0-Engine-Konfiguration (0x89/0x54) Teil der OUT-Armierung
         * ist, falls m20 allein nicht reicht.                          */
        w16(SYS_REG18, (uint16_t)0x89u);             /* 0x2e660          */
        strobe();
        w16(SYS_REG108, (uint16_t)0u);               /* 0x2e670          */
        strobe();
        w16(SYS_REG20, (uint16_t)0x54u);             /* 0x2e6a0          */
        strobe();
        w16(SYS_STAT28, (uint16_t)0x0DA1u);          /* 0x2e6e8          */
        strobe();
        w16(SYS_REG2C, (uint16_t)0u);                /* 0x2e6fc          */
        strobe();
        w16(SYS_REGB0, (uint16_t)14u);               /* 0x2e714          */
        strobe();
        w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e728          */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e738          */
        strobe();
        w16(SYS_MB58, (uint16_t)32u);                /* 0x2e748: Slot 0x20*/
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e760: RESET    */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e78c          */
        strobe();
        w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e7a0: Slot 0   */
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7ac: RESET    */
        strobe();
        w16(SYS_MB58, (uint16_t)14u);                /* 0x2e7b8          */
        strobe();
        w16(SYS_MB58, (uint16_t)1u);                 /* 0x2e7c8: Slot 1   */
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7d4: RESET    */
        strobe();
        w16(SYS_FIFO00, (uint16_t)0x80u);            /* 0x2e7e8          */
        strobe();
        w16(SYS_REG06, (uint16_t)15u);               /* Schritt-9-Fixup   */
        {
            uint16_t v00 = rd16(SYS_FIFO00);
            w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
            w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
        }
    } else if (variant == 13u) {
        /* v6.9 m22 (FW-Mode 30): EXAKTE BOOTCODE-0x20-HANDLER-EMULATION.
         * m20/m21 (16:55/16:59) = EIO+Wedge: Op16@Slot 0x20 OHNE Teardown-
         * Kontext bewaffnet den Empfangsslot, aber die Engine stirbt bei
         * der OUT-Datenannahme. Der Bootcode-0x20-Handler (file 0x3c20)
         * ist das EINZIGE bekannte Rezept, das die Engine nach Slot-
         * Manipulation am Leben haelt: [0x28]:=0x0d21, Fetch 0x20
         * ([0x58]:=14,[0x58]:=32), [0x10]:=8, dann Slot-0- und Slot-1-
         * Reset JE mit [0x08]:=0x40 + [0x10]:=8 VOR Op 16, dann
         * [0x00]:=0x80, [0x108]:=0, W1C 0x20. m22 feuert diese Sequenz
         * KOMPLETT (mit FW-Strobes), OHNE Op16 an Slot 0x20 — reine
         * Bootcode-Kopie. Erwartung: 110 (nichts bewaffnet OUT) aber
         * KEIN Wedge, oder ueberraschenderweise OUT-Annahme.           */
        w16(SYS_STAT28, (uint16_t)0x0D21u);          /* [0x28] Phase     */
        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u);                /* Fetch Slot 0x20  */
        strobe();
        w16(SYS_CTRL10, (uint16_t)8u);              /* nach Fetch        */
        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);                /* Slot 0           */
        strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);                /* Slot 1           */
        strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();
        w16(SYS_REG108, (uint16_t)0u); strobe();
        w16(SYS_EV_LO, (uint16_t)0x20u); strobe();  /* W1C Bit 5         */
        w16(SYS_REG06, (uint16_t)15u);               /* Schritt-9-Fixup   */
        {
            uint16_t v00 = rd16(SYS_FIFO00);
            w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
            w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
        }
    } else if (variant == 14u) {
        /* v6.9 m23 (FW-Mode 31): m22 + OP16 @ SLOT 0x20 IM TEARDOWN-STIL.
         * Wie m20/m21, aber diesmal mit dem vollen Bootcode-Kontext:
         * [0x28]:=0x0d21 und Fetch 0x20 VOR dem Reset, und [0x08]:=0x40
         * + [0x10]:=8 ZWISCHEN Slot-Select und Op 16 (genau wie der
         * Bootcode es bei Slots 0/1 macht). Falls das fehlende Stueck
         * der Teardown-Kontext war, sollte die Engine die OUT-Annahme
         * ueberleben. Reihenfolge pro Slot-Reset: 14, slot, [0x08]:=
         * 0x40, [0x10]:=8, Op 16.                                    */
        w16(SYS_STAT28, (uint16_t)0x0D21u);          /* [0x28] Phase     */
        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u);                /* Fetch Slot 0x20  */
        strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u);                /* Slot 0x20        */
        strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_STAT50, (uint16_t)16u);              /* Op 16 RESET      */
        strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);                 /* Slot 0           */
        strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);                 /* Slot 1           */
        strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();
        w16(SYS_REG108, (uint16_t)0u); strobe();
        w16(SYS_EV_LO, (uint16_t)0x20u); strobe();  /* W1C Bit 5         */
        w16(SYS_REG06, (uint16_t)15u);               /* Schritt-9-Fixup   */
        {
            uint16_t v00 = rd16(SYS_FIFO00);
            w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
            w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
        }
    } else if (variant == 15u) {
        /* v6.10 m24 (FW-Mode 32): BISEKTION A — NUR SLOT-0/1-RESETS.
         * m22 (17:06) bewies: Wedge OHNE Op16@0x20! Killer liegt im
         * gemeinsamen Rest von m20..m23 = {Slot-0/1-Resets, [0x00]-
         * Block}. m24 feuert NUR [0x58]:=14,0,Op16 und 14,1,Op16 —
         * KEIN [0x00]-Write, kein Fixup, kein [0x28]/[0x2c]/[0xb0].
         * OUT-Daten danach: Wedge = Slot-Resets sind toedlich;
         * 110/EPIPE ohne Wedge = Killer ist der [0x00]-Block (m25).
         * Mode-6-Evidenz: Diese Resets allein wedgen NICHT — die
         * Wechselwirkung mit OUT-Daten ist der Test.               */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u); strobe();
        w16(SYS_STAT50, (uint16_t)16u); strobe();
    } else if (variant == 16u) {
        /* v6.10 m25 (FW-Mode 33): BISEKTION B — NUR [0x00]-BLOCK.
         * Das zweite gemeinsame Element von m20..m23: [0x00]:=0x80
         * + Schritt-9-Fixup ([0x06]:=15, [0x00]-RMW 0x400, exakt
         * wie 0x2b5f0+0x28a44: set-then-clear). KEINE Slot-Resets,
         * kein [0x28]/[0x2c]/[0xb0]/Fetch. OUT-Daten danach:
         * Wedge = [0x00]-Block ist toedlich; 110/EPIPE ohne Wedge
         * = Killer ist die Kombination (v6.11) oder die Resets.    */
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();
        w16(SYS_REG06, (uint16_t)15u);
        {
            uint16_t v00 = rd16(SYS_FIFO00);
            w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
            w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
        }
    } else if (variant == 17u) {
        /* v6.10 m26 (FW-Mode 34): OEM-COMMIT-KLASSE (0x2ee6c-Decode).
         * Die zweite Setup-Klasse des OEM feuert NACH dem Fetch ein
         * OP-0-COMMIT am Endpoint ([0x58]:=14, [0x58]:=ep, [0x50]:=
         * 0), dann den [0x10]-RMW-Puls, dann Rezept A (Status-Prime,
         * 0x30dd8). Unser do_fetch liess das Op-0-Commit IMMER weg.
         * Op 0 = vermutlich Re-Arm fuer die NAECHSTE Transaktion =
         * der Data-Stage-Kandidat. m18 (Puls+RezeptA ohne Commit) =
         * EPIPE; m26 testet mit Commit. Slot beim Commit = 0x20
         * (Setup-Slot, Unsicherheit dokumentiert: r0 des 0x30cbc-
         * Aufrufers nicht dekodiert).                                      */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u); strobe();
        w16(SYS_STAT50, (uint16_t)0u);  strobe();   /* OP-0-COMMIT   */
        {
            uint16_t v10;
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 & (uint16_t)0xFFF7u)); strobe();
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 | (uint16_t)0x0008u));  strobe();
        }
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u); strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();    /* Rezept A      */
    } else if (variant == 18u) {
        /* v6.11 m27 (FW-Mode 35): m26 MINUS REZEPT A.
         * m26 (20:16) = EPIPE OHNE Wedge: Op0-Commit + Puls + Rezept A
         * stallt in der OUT-Phase. Verdacht (konsistent mit mode 9/12/
         * 13): Op 2 = IN-Commit ist der Stall-Ausloeser; m18 (Puls +
         * Rezept A OHNE Commit) stallte ebenfalls. m27 laesst das
         * Op-0-Commit ([0x58]:=14, [0x58]:=0x20, [0x50]:=0) und den
         * [0x10]-RMW-Puls drin und streicht NUR Rezept A (14,
         * [0x58]:=1, Op 2). GRUEN = Rezept A war der Killer, Op 0
         * ist der Data-Stage-Re-Arm; EPIPE = auch Op0/Puls stallen;
         * 110 = Rezept A fehlt zum Arming (dann Zeitpunkt variieren). */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u); strobe();
        w16(SYS_STAT50, (uint16_t)0u);  strobe();   /* OP-0-COMMIT   */
        {
            uint16_t v10;
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 & (uint16_t)0xFFF7u)); strobe();
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 | (uint16_t)0x0008u));  strobe();
        }
        /* KEIN Rezept A hier (m27-Kernthese).                      */
    } else if (variant == 19u) {
        /* v6.12 m28 (FW-Mode 36): VERZOEGERTES REZEPT A.
         * Beweislage: m26 (Rezept A am Setup) = EPIPE; m27 (Op0+Puls
         * ohne Rezept A) = 110, 0x20/0x400 feuern nicht. Rezept A
         * ist zum OUT-Arming NOETIG, stallt aber vor den Daten.
         * m28 armt wie m27 (Op0-Commit + [0x10]-Puls) und feuert
         * Rezept A ERST im Datenpfad nach FIFO-Lesen + W1C — der
         * vermutlichen OEM-Logik folgend (Status-Prime am ENDE der
         * Transaktion). GRUEN = bewiesen; EPIPE = Rezept A stallt
         * auch nach Daten (Decode 0x2ee6c-Status-Phase vertiefen). */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)32u); strobe();
        w16(SYS_STAT50, (uint16_t)0u);  strobe();   /* OP-0-COMMIT   */
        {
            uint16_t v10;
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 & (uint16_t)0xFFF7u)); strobe();
            v10 = rd16(SYS_CTRL10);
            w16(SYS_CTRL10, (uint16_t)(v10 | (uint16_t)0x0008u));  strobe();
        }
        /* Rezept A bewusst NICHT hier — erst nach OUT-Daten.        */
    } else if (variant == 20u) {
        /* v6.13 m29 (FW-Mode 37): DECODE-RUNDE 18 — OEM-DEFAULT-COMMIT
         * 0x2db08(r0=1), der Pfad fuer EP0/wIndex=0 UND fuer unseren
         * exakten Request (bm=0x40 vendor, breq=0 HOST_FORMAT, wlen=4;
         * OEM-Vendor-Tabelle kennt nur breq 1/2): Setup-Fetch-Klasse
         * 0x2e868 -> OUT-Zweig 0x2ed58 -> vendor 0x2f1c0 -> breq!=1,
         * breq!=2 -> 0x2f268 -> 0x30d1c -> 0x2db08(r0=1) =
         *   [0x58]:=14,S; [0x58]:=1,S; [0x50]:=1,S  (OP 1 @ SLOT 1!)
         * Danach pollt der OEM Bit 0x400 (OUT-Daten). Der m26-Commit
         * (Op 0 @ 0x20) war der EP-Slot-Pfad (Tabelle 2/3/5/6/8) —
         * fuer EP0 falsch. Op 1 @ Slot 1 = Arming, NICHT Stall.    */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)1u); strobe();   /* OP 1 @ SLOT 1  */
    } else if (variant == 21u) {
        /* v6.14 m30 (FW-Mode 38): DECODE-RUNDE 19 — BOOTCODE-SLOT-CONFIG
         * (0x39f0 UND 0x3c20, zwei unabhaengige Zeugen) OHNE die Wedge-
         * Verdaechigen. BEIDE Bootcode-Handler schreiben zusaetzlich
         * [0x28]:=0x0D21 (Engine-Mode) — m22/m23 replizierten DAS und
         * wedgten; im Haupt-FW-Modus ([0x28] live 0xBDA1, Bit-0x80-
         * Differenz) ist der Mode-Write der Killer, NICHT die Slot-
         * Konfig. Weiter weg gelassen: [0x108], [0xb0], [0x06]:=15,
         * [0x00]-RMW (m25-Wedge-Klasse). Rezept (0x3c24-0x3cf0):
         *   fetch(0);  [0x08]:=0x40; [0x10]:=8; [0x50]:=0x10 (Op16 S0)
         *   fetch(1);  [0x08]:=0x40; [0x10]:=8; [0x50]:=0x10 (Op16 S1)
         *   [0x00]:=0x80 (Slot-Trigger; v5.9/do_ep0_stall harmlos)
         * [0x08]:=0x40 = EP0-Max-Packet-Konfig — DER Beweis-Hebel:
         * Unser ReArm (Bit-1-Handler, v5.6 Schritt 7) schreibt fuer
         * Slot 0/1 NUR (14,N)+Op16, NIE [0x08]:=0x40/[0x10]:=8 —
         * die EP0-Slots stehen auf 0. Der Bootcode akzeptiert mit
         * dieser Konfig EP0-OUT-Daten (Firmware-Download!).
         * Danach READBACK (Config-Stick-Beweis, Reply[24..31]).   */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();  /* Op16 @ SLOT 0 */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();  /* Op16 @ SLOT 1 */
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();  /* Slot-Trigger  */
        /* READBACK: haftet die Konfig am Slot? (Soll: 0x40/8 je Slot) */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        s_gs_cfg08_s0 = rd16(SYS_REG08);
        s_gs_cfg10_s0 = rd16(SYS_CTRL10);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        s_gs_cfg08_s1 = rd16(SYS_REG08);
        s_gs_cfg10_s1 = rd16(SYS_CTRL10);
    } else if (variant == 22u) {
        /* v6.15 m31 (FW-Mode 39): DECODE-RUNDE 19b — m30-Befund:
         * Slot-Config stickt (Readback 0x40/8 je Slot), KEIN Wedge,
         * aber 110 — Config allein armt nicht. Der fehlende Teil ist
         * der ctx-Epilog im Bootcode-0x800-Parser (0x48f0-0x4918):
         *   if ctx[0xc]==4: fetch(0); [0x50]:=2 (OP 2 @ SLOT 0!);
         *                     ctx[0xc]:=6  (= ERWARTET OUT-DATEN)
         *   if ctx[0xc]==3: fetch(1); [0x50]:=2; ctx:=5
         * Das OUT-Daten-Arming ist also OP 2 @ SLOT 0 NACH der
         * Slot-Config — m26/v6.2 testeten Op2 nur OHNE Config (EPIPE),
         * m30 nur Config ohne Op2 (110). Bootcode-Parser-Route fuer
         * breq==0 ist ctx:=7 (idle) — selbst der Bootcode wuerde
         * HOST_FORMAT nur per Epilog-Op2 bewaffnen. m31 = m30-Rezept
         * + Rezept A @Slot0 (14/[0x58]:=0/[0x50]:=2) am Setup-Edge. */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();  /* Op16 @ SLOT 0 */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();  /* Op16 @ SLOT 1 */
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();  /* Slot-Trigger  */
        /* ctx-Epilog-Replikation: fetch(0) + OP 2 @ SLOT 0           */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();     /* OP 2 @ SLOT 0 */
        /* READBACK (wie var 21)                                     */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        s_gs_cfg08_s0 = rd16(SYS_REG08);
        s_gs_cfg10_s0 = rd16(SYS_CTRL10);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        s_gs_cfg08_s1 = rd16(SYS_REG08);
        s_gs_cfg10_s1 = rd16(SYS_CTRL10);
    } else if (variant == 23u) {
        /* v6.16 m32 (FW-Mode 40): ENGINE-MODE-TEST nach m31-EPIPE
         * (Op2@Slot0 stallt MIT Config — Op2 bleibt Stall in der
         * Haupt-FW). Verbleibender Delta zum funktionierenden
         * Bootcode-Rezept ist der MODE: BEIDE Bootcode-Handler
         * (0x39f0/0x3c20) schreiben [0x28]:=0x0D21 als ERSTE Aktion;
         * Haupt-FW live = 0xBDA1 (= 0xB000-Status + 0x0DA1), einzige
         * Konfig-Differenz: BIT 7 (0x80). m22/m23 wedgten mit dem
         * [0x28]-Write — aber IMMER zusammen mit dem m25-Killer-Block
         * ([0x00]-RMW/[0x06]:=15). m32 testet [0x28] ISOLIERT im
         * 0x3c20-Kontext: [0x28]:=0x0D21, [0x38]:=0x51C,
         * fetch(0x20)+[0x10]:=8 (Setup-Slot), volle Slot-Config 0/1,
         * [0x00]:=0x80. WEG: Op2, [0x20]-Write (Haupt-FW lebt von
         * 0x54!), [0x108], [0x30]-Blind-W1C.
         * WEDGE-RISIKO BEKANNT (dann: make flash heilt; Ausweg
         * m33 = Mode-Write zur FW-INIT-Zeit statt live).          */
        w16(SYS_STAT28, (uint16_t)0x0D21u); strobe();  /* ENGINE-MODE */
        w16(SYS_FCNT,   (uint16_t)0x051Cu); strobe();  /* 0x3c20      */
        w16(SYS_MB58, (uint16_t)14u); strobe();        /* fetch(0x20) */
        w16(SYS_MB58, (uint16_t)0x20u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();     /* Setup-Slot  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();    /* Op16 @ S0   */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();    /* Op16 @ S1   */
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();    /* Trigger     */
        /* READBACK inkl. [0x28]: haelt Bit-7-Clear? (0xBD21/0x0D21?) */
        s_gs_cfg28 = rd16(SYS_STAT28);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        s_gs_cfg08_s0 = rd16(SYS_REG08);
        s_gs_cfg10_s0 = rd16(SYS_CTRL10);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        s_gs_cfg08_s1 = rd16(SYS_REG08);
        s_gs_cfg10_s1 = rd16(SYS_CTRL10);
    } else if (variant == 24u) {
        /* v6.17 m33 (FW-Mode 41): VOLLSTAENDIGE 0x39f0-RESET-KONFIG.
         * m32-Befund: [0x28]:=0x0D21 haelt (Readback 0x0D21!), KEIN
         * Wedge — Bit 7 ist NICHT der Schalter; m22/m23-Wedge-Schuld
         * liegt endgueltig beim [0x00]-Block (m25). 0x4a84-Decode:
         * Slot-Reset-Schleife (fetch 4..15, [0x08]:=0, Slot 2:
         * 0x200/0x40) — KEIN EP0-Arm, Sackgasse.
         * LETZTER GROSSER DELTA: [0x20] (EP-Config!) — Haupt-FW
         * lebt von 0x54 (Bit 2/4/6), der Bootcode-Reset-Handler
         * 0x39f0 schreibt [0x20]:=0 (BEVOR [0x28] kommt!).
         * m33 = die KOMPLETTE 0x39f0+0x3c20-Sequenz am Setup-Edge:
         *   [0x20]:=0; [0x28]:=0x0D21; [0x38]:=0x51C;
         *   fetch(0x20); [0x10]:=8; Slot-Config 0/1 (0x40/8/Op16);
         *   [0x00]:=0x80; [0x108]:=0; [0xb0]:=0xc.
         * WEG: Op2 (m31: stallt), [0x06]:=15/[0x00]-RMW (m25-Killer).
         * RISIKO: [0x20]:=0 kann die Bulk-EPs lahmlegen (fuer den
         * Probe-Lauf irrelevant — 0x53/EP0 bleiben) und evtl. EP0-IN
         * stoeren (dann 0x53 still = Info!). Reboot/flash heilt.  */
        w16(SYS_REG20,  (uint16_t)0x0000u); strobe();  /* EP-CONFIG 0 */
        w16(SYS_STAT28, (uint16_t)0x0D21u); strobe();  /* Engine-Mode*/
        w16(SYS_FCNT,   (uint16_t)0x051Cu); strobe();  /* 0x3c20     */
        w16(SYS_MB58, (uint16_t)14u); strobe();        /* fetch(0x20)*/
        w16(SYS_MB58, (uint16_t)0x20u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();     /* Setup-Slot  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();    /* Op16 @ S0  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_REG08, (uint16_t)0x40u); strobe();
        w16(SYS_CTRL10, (uint16_t)8u);   strobe();
        w16(SYS_STAT50, (uint16_t)0x10u); strobe();    /* Op16 @ S1  */
        w16(SYS_FIFO00, (uint16_t)0x80u); strobe();    /* Trigger    */
        w16(SYS_REG108, (uint16_t)0u);    strobe();    /* 0x39f0     */
        w16(SYS_REGB0,  (uint16_t)0x0Cu); strobe();    /* 0x39f0     */
        /* READBACK: [0x20] (Soll 0 — haelt 0 oder reverts zu 0x54?),
         * [0x28] (Soll 0x0D21), Slot-0-Config                     */
        s_gs_cfg20 = rd16(SYS_REG20);
        s_gs_cfg28 = rd16(SYS_STAT28);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)0u);  strobe();
        s_gs_cfg08_s0 = rd16(SYS_REG08);
        s_gs_cfg10_s0 = rd16(SYS_CTRL10);
    } else if (variant == 25u) {
        /* v6.18 m34 (FW-Mode 42): KEINE Writes am Setup-Edge — die
         * KOMPLETTE 0x39f0-Konfig laeuft EINMAL zur FW-INIT-Zeit
         * (gs_init_config, erster poll). m33-Befund: alle Writes am
         * Setup-Edge halten ([0x20]=0, [0x28]=0x0D21), Engine bleibt
         * trotzdem stumm → These: die Engine braucht die EP-Konfig
         * VOR dem ersten Setup (wie der Bootcode ab Reset).
         * var 25 = reine BEOBACHTUNG: Readback am Setup-Edge zeigt,
         * ob die INIT-Konfig bis zum Setup gehalten hat ([0x20]=0,
         * [0x28]=0x0D21) oder von Engine/FW revertiert wurde
         * ([0x20]=0x54, [0x28]=0xBDA1). Datenpfad wie var 24.   */
        s_gs_cfg20   = rd16(SYS_REG20);
        s_gs_cfg28   = rd16(SYS_STAT28);
        s_gs_cfg08_s0 = rd16(SYS_REG08);
        s_gs_cfg10_s0 = rd16(SYS_CTRL10);
    } else if (variant >= 26u && variant <= 28u) {
        /* v6.19 m35 (FW-Mode 43/44/45): BOOTCODE-BREQ-1-EXAKT.
         * Beweisbasis (bc_full.dis, VA=0x1000000+off, 2026-12-20):
         * Der Bootcode armiert die EP0-OUT-Datenstufe im Vendor-OUT-
         * breq-1-Pfad (0x1004314-0x1004384) mit GENAU DREI Schritten:
         *   1) RAM: [ctx_bc+0x60] := wLength
         *      (Bootcode: [r4,#0x14], r4 = *(0xa310)+0x4c, 0x1004360)
         *   2) fetch(SLOT 1) via Helper 0x1004970:
         *      [0x58]:=14; [0x58]:=1 — OHNE Strobe (Helper strobt
         *      nicht; Mailbox committet autonom, v5.4-Beweis 0x30d08)
         *   3) [0x50]:=2 = Op 2 @ Slot 1 — OHNE Strobe (0x1004374)
         * KEIN W1C-1, KEIN [0x00], KEIN [0x06], KEIN [0x28]-Mode,
         * KEIN Slot-Flush — alle live bewiesenen Wedge-Killer
         * (m25-Killer-Block, v5.7-ReArm-Teardown) bleiben draussen.
         * Die bisherigen OUT-Varianten trafen das Original-Rezept
         * nie: m9 = W1C-1 + Op2 am AKTUELLEN Slot + Strobes (EPIPE),
         * var 3/m12 = fetch(1)+Op2 MIT Strobes (nie gelaufen).
         * Datenpfad bleibt die var>=21-0x4424-Replikation im Poll
         * (fetch(0), fcnt=[0x38], Op16@Slot0 falls fcnt!=0, W1C).
         * Varianten: 26 (Mode 43) = exakt wie oben (HAUPTKANDIDAT);
         * 27 (Mode 44) = wie 26, aber MIT Strobe nach jedem der 3
         * Registerwrites (Strobe-Isolation); 28 (Mode 45) = wie 26,
         * aber OHNE ctx-RAM-Write (ctx-Isolation). Der ctx-Pointer
         * wird mit Range-Check validiert und im Reply [24..27]
         * diagnosesichert (Readback des Beschreibfelds in [28..31]). */
        uint32_t ctx_bc = *(volatile uint32_t *)0x0000A310u;
        s_m35_ctx = ctx_bc;
        s_m35_rb  = 0u;
        if (variant != 28u &&
            ctx_bc >= 0x00000100u && ctx_bc < 0x01000000u) {
            *(volatile uint32_t *)(ctx_bc + 0x60u) = (uint32_t)wlen;
            s_m35_rb = *(volatile uint32_t *)(ctx_bc + 0x60u);
        }
        if (variant == 27u) {                /* Strobe-Isolation */
            w16(SYS_MB58, (uint16_t)14u); strobe();
            w16(SYS_MB58, (uint16_t)1u);  strobe();
            w16(SYS_STAT50, (uint16_t)2u); strobe();
        } else {                             /* Bootcode-exakt, strobe-frei */
            w16(SYS_MB58, (uint16_t)14u);
            w16(SYS_MB58, (uint16_t)1u);
            w16(SYS_STAT50, (uint16_t)2u);
        }
    } else if (variant == 29u) {
        /* v6.20 m38 (FW-Mode 46): BOOTCODE-INIT-DELTA 0x1002c5c EXAKT
         * (bc_full.dis 0x10032c0-0x1003394, Literal-Pool verifiziert)
         * + var-27-Arm (OEM-exakt, MIT Strobes). m35/m36-Befund:
         * der OEM-Arm allein stallt (Op2@Slot1 = Stall in der
         * openfw-Engine) → THESE: der Engine-Zustand fehlt. Das
         * Bootcode-Init (STROBE-FREI, 16-Bit-Writes, exakte
         * Reihenfolge) schreibt als DELTA gegen alles bisher
         * Getestete: [0x18]:=9 (live 0x89 im OEM-rearm!),
         * [0x2c]:=0 (bisher nur 0x89-rearm-Kontext), [0x58]:=0
         * VOR dem Trigger, [0x108] VOR (statt nach) dem Trigger.
         * ID-Gate [0xe4]<<16|[0xe0] >>8 == 0x1581 nur gelesen
         * (read-only, Diagnose im Reply). */
        s_m38_id_e0 = rd16(SYS_IDE0);
        s_m38_id_e4 = rd16(SYS_IDE4);
        w16(SYS_REG18,   (uint16_t)9u);      /* 0x100332c: STROBE-FREI (bc) */
        w16(SYS_REG108,  (uint16_t)0u);       /* 0x1003338: strobe-frei       */
        w16(SYS_STAT28,  (uint16_t)0x0D21u);  /* 0x1003344: strobe-frei       */
        w16(SYS_REG2C,   (uint16_t)0u);       /* 0x1003350: strobe-frei       */
        w16(SYS_REG20,   (uint16_t)0u);       /* 0x100335c: strobe-frei       */
        w16(SYS_MB58,    (uint16_t)0u);       /* 0x1003368: strobe-frei       */
        w16(SYS_FIFO00,  (uint16_t)0x80u);    /* 0x1003374: Trigger           */
        w16(SYS_REGB0,   (uint16_t)0x0Cu);    /* 0x1003388: strobe-frei       */
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        /* var-27-Arm (OEM-exakt, MIT Strobes — einzige Aenderung
         * gegen m36 ist das Init-Delta davor):                  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 30u) {
        /* v6.21 m39 (FW-Mode 47): OEM-WERT-DELTA. CLI-R3-Befund: die
         * OEM-Werte [0x18]:=0x89 (0x2e660), [0x20]:=0x54 (0x2e6a0),
         * [0x28]:=0x0DA1 (0x2e6e8, Gate!=0-Zweig, Bit 7 SET — nie
         * getestet, m32 testete nur Bit-7-CLEAR 0x0D21) stammen aus
         * dem Bit-1-Handler, der unter openfw NIE feuert. m38 bewies:
         * Bootcode-Init-Werte (9/0/0x0D21) halten, aendern aber die
         * Op2-Semantik nicht. var 30 = IDENTISCHE Init-Sequenz wie
         * var 29 (strobe-frei, gleiche Reihenfolge), NUR die drei
         * OEM-Werte statt der Bootcode-Werte — danach var-27-Arm
         * (OEM-exakt, MIT Strobes). EINZIGE Aenderung gegen m38-EPIPE
         * = die drei Werte. Reply var>=30: [24..25]=[0x18]-RB
         * (Soll 0x89), [26..27]=[0x2c]-RB (Soll 0), [28..29]=
         * [0x20]-RB (Soll 0x54), [30..31]=[0x28]-RB (Soll 0x0DA1|
         * Statusbits).                                                   */
        w16(SYS_REG18,   (uint16_t)0x89u);   /* OEM 0x2e660 statt 9  */
        w16(SYS_REG108,  (uint16_t)0u);       /* wie var 29            */
        w16(SYS_STAT28,  (uint16_t)0x0DA1u); /* OEM 0x2e6e8: Bit 7 SET*/
        w16(SYS_REG2C,   (uint16_t)0u);       /* wie var 29            */
        w16(SYS_REG20,   (uint16_t)0x54u);   /* OEM 0x2e6a0 statt 0  */
        w16(SYS_MB58,    (uint16_t)0u);       /* wie var 29            */
        w16(SYS_FIFO00,  (uint16_t)0x80u);    /* Trigger              */
        w16(SYS_REGB0,   (uint16_t)0x0Cu);    /* wie var 29            */
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        /* var-27-Arm (OEM-exakt, MIT Strobes):                        */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_MB58, (uint16_t)1u);  strobe();
        w16(SYS_STAT50, (uint16_t)2u); strobe();
    } else if (variant == 31u) {
        /* v6.22 m41 (FW-Mode 48): ENGINE-STROBE-ISOLATION. CLI-R4:
         * Der OEM-Arm 0x2dbe4(1) macht NUR 3 Register-Writes + 3
         * Strobes via [B+0x1e] mit B = 0x04000000 (ENGINE_BASE)
         * waehrend Engine-Ops (vier exakte Matches) — unsere
         * Strobes gingen fix ans Config-Fenster. var 31 = var 30
         * (OEM-Wert-Init + Arm identisch), EINZIGE Aenderung: die
         * 3 Arm-Strobes gehen an 0x0400001e statt 0x0200001e.
         * Readback-Layout wie var 30 (Reply var>=30-Zweig).
         * RISIKO: Engine-Fenster-Write 0x1234 @ +0x1e ist OEM-
         * legal (0x2dbe4-Strobes), CAN-Aus nicht noetig (E6/
         * Doorbell unberuehrt); flash heilt trotzdem.            */
        w16(SYS_REG18,   (uint16_t)0x89u);
        w16(SYS_REG108,  (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0DA1u);
        w16(SYS_REG2C,   (uint16_t)0u);
        w16(SYS_REG20,   (uint16_t)0x54u);
        w16(SYS_MB58,    (uint16_t)0u);
        w16(SYS_FIFO00,  (uint16_t)0x80u);
        w16(SYS_REGB0,   (uint16_t)0x0Cu);
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        /* var-27-Arm, ABER Strobes ins ENGINE-Fenster (das Delta): */
        w16(SYS_MB58, (uint16_t)14u); strobe_eng();
        w16(SYS_MB58, (uint16_t)1u);  strobe_eng();
        w16(SYS_STAT50, (uint16_t)2u); strobe_eng();
    } else if (variant == 32u) {
        /* v6.23 m42 (FW-Mode 49): 0x2b5f0-ENGINE-DOORBELL vor dem
         * Arm. m40 (breq-1, OEM-legaler Request) und m41 (Engine-
         * Strobes) waren BEIDE EPIPE — breq-legalitaet NOTWENDIG,
         * aber NICHT HINREICHEND; es fehlt ein zusaetzlicher
         * Schritt. Der konkreteste Kandidat aus CLI-R4: der
         * breq-2-Pfad ruft VOR dem Arm 0x2b5f0 auf (0x30f54).
         * var 32 = var 31 IDENTISCH (OEM-Wert-Init, Arm mit
         * ENGINE-Strobes), EINZIGE Aenderung: eng_doorbell_2b5f0()
         * VOR dem Arm (OEM-Reihenfolge: Doorbell dann Arm).
         * CAN-SAFETY: [E6]:=15 loescht die Transceiver-Bits
         * (Standby, s. board_hal.c), Doorbell 0x400 ist kein
         * GCH-Enable; CAN-Kanaele bleiben unkonfiguriert.
         * Readback-Layout wie var 30/31 (Reply var>=30-Zweig).     */
        w16(SYS_REG18,   (uint16_t)0x89u);
        w16(SYS_REG108,  (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0DA1u);
        w16(SYS_REG2C,   (uint16_t)0u);
        w16(SYS_REG20,   (uint16_t)0x54u);
        w16(SYS_MB58,    (uint16_t)0u);
        w16(SYS_FIFO00,  (uint16_t)0x80u);
        w16(SYS_REGB0,   (uint16_t)0x0Cu);
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        /* DAS DELTA: OEM-Doorbell (breq-2-Pfad) VOR dem Arm:        */
        eng_doorbell_2b5f0();
        /* Arm identisch var 31 (Strobes im ENGINE-Fenster):         */
        w16(SYS_MB58, (uint16_t)14u); strobe_eng();
        w16(SYS_MB58, (uint16_t)1u);  strobe_eng();
        w16(SYS_STAT50, (uint16_t)2u); strobe_eng();
    } else if (variant == 33u) {
        /* v6.24 m43 (FW-Mode 50): 0x1000-DATEN-EVENT-SERVICE. Decode-5
         * (fw.dis 0x2e134-0x2e2ac, 2026-12-20): Der OEM-Haupt-FW-Event-
         * Handler bedient EP0-OUT-Daten ueber EVENT-BIT 0x1000 im
         * Eventwort [0x30] — NICHT 0x20/0x400, auf die unser Dispatcher
         * bisher lauschte (deshalb out_seen=0 in ALLEN m-Laeufen!).
         * Service-Sequenz (instruktionsgenau 0x2e238-0x2e2ac):
         *   [0x30]:=0x1000 (W1C), Strobe(CONFIG!), [0x34]:=0 (0x30b4c),
         *   Strobe, [0x58]:=14 (Fetch), Strobe (0x30d08), [0x58]:=2
         *   (SLOT 2 — der fruehere Decode "32" war ein Miss-Read!),
         *   Strobe, fcnt=[0x38] lesen, Strobe;
         *   fcnt==0 → [0x50]:=16 (Op16 = Completiion), Strobe;
         *   fcnt!=0 → FIFO [0x40] fcnt Bytes kopieren (0x2e2b8+).
         * Strobes hier CONFIG-Fenster (via ctx[0]=0x02000000), NICHT
         * Engine — anders als beim Arm ([B+0x1e]). var 33 = var 31
         * IDENTISCH (OEM-Wert-Init + Op2-Arm mit Engine-Strobes, KEIN
         * Doorbell — die ist nur breq-2), EINZIGES Delta = der
         * 0x1000-Handler im Dispatcher (s. gs_out-Trigger var>=33).  */
        w16(SYS_REG18,   (uint16_t)0x89u);
        w16(SYS_REG108,  (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0DA1u);
        w16(SYS_REG2C,   (uint16_t)0u);
        w16(SYS_REG20,   (uint16_t)0x54u);
        w16(SYS_MB58,    (uint16_t)0u);
        w16(SYS_FIFO00,  (uint16_t)0x80u);
        w16(SYS_REGB0,   (uint16_t)0x0Cu);
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        /* Arm identisch var 31 (Op2-Kette, Engine-Strobes):          */
        w16(SYS_MB58, (uint16_t)14u); strobe_eng();
        w16(SYS_MB58, (uint16_t)1u);  strobe_eng();
        w16(SYS_STAT50, (uint16_t)2u); strobe_eng();
    } else if (variant == 34u) {
        /* v6.25 m44 (FW-Mode 51): STALE-CLEAR + SERVICE-CAP. m43-Befund:
         * 0x1000 (und 0x2000) sind SEIT BOOT gelatcht (ev_lo=0x3006 in
         * P1!) — der m43-Handler feuerte SOFORT nach dem Arm auf den
         * Stale-Bit (mehrfach: Fetch/Op16-Spam) und wedgte die Engine;
         * EPIPE kam bei kaputtem Arm-Zustand. var 34 = var 33 IDENTISCH
         * (Init, Arm, 0x1000-Handler), EINZIGE Deltas: (a) NACH dem Arm
         * W1C [0x30]:=0x1000 und [0x30]:=0x2000 (+Strobes) — Stale-Bits
         * weg, der Handler feuert nur noch auf FRISCHE Events; (b) der
         * Handler laeuft max 3x pro Arm (s_m44_runs, Zaehler im Reply
         * via dispatched+=1 je Lauf) — Wedge-Schutz.                    */
        w16(SYS_REG18,   (uint16_t)0x89u);
        w16(SYS_REG108,  (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0DA1u);
        w16(SYS_REG2C,   (uint16_t)0u);
        w16(SYS_REG20,   (uint16_t)0x54u);
        w16(SYS_MB58,    (uint16_t)0u);
        w16(SYS_FIFO00,  (uint16_t)0x80u);
        w16(SYS_REGB0,   (uint16_t)0x0Cu);
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        /* Arm identisch var 31/33 (Op2-Kette, Engine-Strobes):          */
        w16(SYS_MB58, (uint16_t)14u); strobe_eng();
        w16(SYS_MB58, (uint16_t)1u);  strobe_eng();
        w16(SYS_STAT50, (uint16_t)2u); strobe_eng();
        /* DAS m44-DELTA (a): Stale-Events seit Boot loeschen:            */
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();
        w16(SYS_EV_LO, (uint16_t)0x2000u); strobe();
        s_m44_runs = 0u;
    } else if (variant == 35u) {
        /* v6.26 m45 (FW-Mode 52): COUNT-ONLY-0x1000-OBSERVER, OP2-FREI.
         * m44-Befund (22:37): EPIPE + WEDGE TROTZ Stale-Clear + Cap 3.
         * Zwei offene Fragen, die DIESER Lauf beantwortet:
         *  (1) Feuert ein FRISCHES 0x1000 beim echten OUT-Transfer
         *      ueberhaupt? (m43/m44: Der Wedge killte die 0x53-Readback —
         *      dispatched war NIE nach dem Transfer lesbar!)
         *  (2) Ist der WEDGE-Ausloeser die Service-Sequenz (Fetch/Slot/
         *      Op16/FIFO) oder schon Arm/W1C alleine?
         * Design (minimales Delta zur bewiesenen 110-Regime var 1/m10):
         *   Arm = 14 + W1C 1 (KEIN Op2 = kein IN-Prime-Stall-Verdacht,
         *   KEINE Init-Writes), Stale-Clear NUR 0x1000 (das 0x2000-W1C
         *   entfaellt = zweiter Bisektionsschritt gegen m44), Handler
         *   = reiner Zaehler (s. Dispatcher var>=35): W1C 0x1000 +
         *   Strobe, s_m44_runs++/s_gs_dispatched++, NICHTS ANDERES.
         * URTEILSMATRIX: dispatched>=1 (bei EPIPE ODER 110) = 0x1000
         *   feuert auf den ECHTEN Transfer, kein Wedge = Service war
         *   der m44-Wedge → m46 = Service-Schritte einzeln addieren.
         *   dispatched=0, kein Wedge = 0x1000 feuert in der 110-Regime
         *   nicht (Op2/Init war noetig ODER Event-These falsch).
         *   Wedge = Arm/W1C ist schon der Ausloeser → m46 W1C weg.     */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
    } else if (variant == 36u) {
        /* v6.28 m47 (FW-Mode 53): ARM IDENTISCH var 35 (m46 bewiesen:
         * dispatched=1, KEIN Wedge, 110-Regime). Nur der Handler addiert
         * die READ-Schritte des OEM-Service — s. Dispatcher var>=36.   */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
    } else if (variant == 37u) {
        /* v6.29 m48 (FW-Mode 54): ARM IDENTISCH var 35/36 (m46: Arm/
         * W1C wedge-frei, dispatched=1; m47-WEDGE kam aus der Handler-
         * READ-Kette). Nur der Handler unterscheidet sich — s. var>=37. */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
    } else if (variant == 38u) {
        /* v6.30 m50 (FW-Mode 55): ARM IDENTISCH var 35/36/37 + ZUSAETZ-
         * LICH seen/data-Reset (One-Shot-Pop-Guard braucht seen==0
         * am 1. Feuer). Handler: m48-Kette + Pop nur am 1. Feuer.  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 39u) {
        /* v6.31 m51 (FW-Mode 56): ARM IDENTISCH var 38. Handler var 39
         * = m48-Kette (KEIN Pop — der Event-Zeit-Pop ist toedlich,
         * m47+m50). Der POP passiert spaet via Mode 57 (py-gesteuert,
         * 0x53-Zeitpunkt = bewiesen harmlos, s. P2-fifo40-Dumps).  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 41u) {
        /* v6.32 m52 (FW-Mode 58): ARM IDENTISCH var 38/39 (m46 bewiesen:
         * 14 + W1C 1 + Stale-Clear 0x1000 wedge-frei). Handler var 41 =
         * m48-Kette, EINZIGES DELTA: SLOT 0 statt SLOT 2 — m52 fragt
         * den COUNT des OUT-Daten-Slots ab (Registerkarte: 0 = Slot 0
         * lt. Bootcode OUT-Daten). m51-Befund: Slot 2 zaehlt 8 (= Setup-
         * Groesse), Daten (4 B) woanders — Slot 0 ist der Kandidat.  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 42u) {
        /* v6.34 m54 (FW-Mode 59): ARM IDENTISCH var 38/39/41 (m46
         * bewiesen: 14 + W1C 1 + Stale-Clear 0x1000 wedge-frei).
         * Handler var 42 = m48-Kette mit SLOT 2 — m53 (23:57) bewies:
         * Slot 0 zaehlt NIE (auch eigene Poll-Pakete nicht!), 0x1000
         * ist reiner BULK-Empfang (Poll-Pakete latchten es, Handler-
         * Cap 3 erreicht; die Data-Stage-Retries latchten NICHTS,
         * ev_hi blieb 0). m54 beobachtet den SLOT-2-Count LIVE. */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 43u) {
        /* v6.35 m55 (FW-Mode 60): BOOT-PROFIL-IDLE-ARM. Decode-Runde
         * 23:38: Der OEM-Breq-1-Pfad (0x2f1c0) macht KEIN EP0-OUT-
         * Arming (nur ctx[0x18]:=wVal + ctx[0]:=0x200 = "Payload
         * via Bulk") — die NAK-Engine ist OEM-by-design. Die EINZIGE
         * EP0-OUT-Maschinerie steckt im BOOTCODE (0x48f0: breq==1 →
         * ctx:=6; 0x4424: 0x400-Event → fetch(0)/SLOT 0/fcnt/Op16).
         * ALLE bisherigen Rezepte schrieben zur SETUP-KANTE — zu
         * spaet, wenn die Engine die Data-Stage-Akzeptanz beim
         * Setup-Ankommen sampelt. m55 setzt das BOOT-Profil zur
         * ARM-ZEIT (idle, komplett vor dem Transfer):
         *   [0x20]:=0, [0x28]:=0x0D21 (Bit 7 CLEAR; m32: haelt und
         *   Bulk ueberlebt), [0x08]:=0x40/[0x10]:=8 (Slot-0-Config
         *   wie bootcode 0x39f0), [0x38]:=8 (bootcode-Wert),
         *   [0x00]:=0x80, [0x108]:=0, [0xb0]:=0xc.
         * [0x18] BEWUSST UNBERUEHRT (0x39f0 schreibt es nicht;
         * m56-Variante). KEINE Fetches/Ops im Arm (idle, nichts
         * pendend — m47/m50-Wedge-Lehre). */
        w16(SYS_REG20,   (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0D21u);
        w16(SYS_REG08,   (uint16_t)0x40u);
        w16(SYS_CTRL10,   (uint16_t)8u);
        w16(SYS_FCNT,     (uint16_t)8u);
        w16(SYS_FIFO00,   (uint16_t)0x80u);
        w16(SYS_REG108,   (uint16_t)0u);
        w16(SYS_REGB0,    (uint16_t)0x0Cu);
        /* Standard-Arm-Schwanz wie var 38/39/41/42: */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 44u) {
        /* v6.36 m56 (FW-Mode 61): LETZTER WURF. m55 (0x39f0-Profil
         * zur ARM-ZEIT) war STUMM: 110, kein 0x400/0x20, Slot-Kurve
         * flach, seen=0, zlp=0 — die dritte Beweislast fuer die
         * Engine-Grenze. m56 addiert die RESTLICHEN Boot-Deltas und
         * den nie getesteten COMMIT-Schritt:
         *   (a) [0x18]:=0x89 — Boot-EP-Config (live 0x6189; m55
         *       liess es weg, weil 0x39f0 es nicht schreibt — aber
         *       der Boot-ZUSTAND ist 0x89),
         *   (b) [0x38]:=4 — exakte wLen-Variante (m15 testete
         *       [0x38]:=wLen nur zur SETUP-KANTE = zu spaet),
         *   (c) Op16-COMMIT am Arm-Ende (Bootcode-0x39f0-Muster:
         *       fetch + Slot 0, dann [0x50]:=16+Strobe — evtl.
         *       wird die Konfiguration fuer die Engine erst per
         *       Op16 gueltig; m55 schrieb NUR Register).
         * Handler identisch var 43 (0x400/0x20-Observer mit
         * Op16-Completion + 0x1000-S0-Kette, Cap 3).
         * ERWARTUNG: STUMM/110 → Engine-Grenze ENDGUELTIG, Achse
         * schliessen (6/7 dokumentieren, E2E bleibt slcan/Bulk).
         * Arm-Still/Wedge nach Op16 = AUCH Erkenntnis (Op16 braucht
         * Transfer-Kontext), make flash heilt. */
        w16(SYS_REG20,   (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0D21u);
        w16(SYS_REG18,   (uint16_t)0x89u);
        w16(SYS_REG08,   (uint16_t)0x40u);
        w16(SYS_CTRL10,   (uint16_t)8u);
        w16(SYS_FCNT,     (uint16_t)4u);
        w16(SYS_FIFO00,   (uint16_t)0x80u);
        w16(SYS_REG108,   (uint16_t)0u);
        w16(SYS_REGB0,    (uint16_t)0x0Cu);
        /* Standard-Arm-Schwanz wie var 38/39/41/42/43: */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear    */
        /* (c) Op16-Commit am idle-Ende (0x39f0-Muster): */
        w16(SYS_MB58, (uint16_t)14u);  strobe();   /* fetch            */
        w16(SYS_MB58, (uint16_t)0u);   strobe();   /* Slot 0           */
        w16(SYS_STAT50, (uint16_t)16u); strobe();  /* Op16 Completion  */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 45u) {
        /* v6.38 m57 (FW-Mode 62): BOOT-INIT-EXAKT (bc_full-Decode
         * 0x10032c4): Der Bootcode initialisiert die Engine mit
         * EINER Sequenz, die NIE exakt angelegt wurde:
         *   [0x18]:=9 (EXAKT — m56 testete 0x89 = 9|0x80!),
         *   [0x108]:=0, [0x28]:=0x0D21, [0x2c]:=0 (NIE getestet!),
         *   [0x20]:=0, [0x58]:=0 (MB-clear), [0x00]:=0x80,
         *   [0xb0]:=0xC.
         * GEGEN m55/m56: KEINE RAM-FW-Zusaetze [0x08]:=0x40 /
         * [0x10]:=8 / [0x38] (stammen aus 0x39f0-RAM-Init, schreibt
         * die Boot-Init NICHT). Handler var 45 (0x400/0x20/0x800-
         * Observer, W1C an [0x30]). ERWARTUNG: ACK = GRUEN; Latch =
         * Mapping-Glied gefunden; STUMM = Grenze gilt auch fuer
         * die exakte Boot-Konfig. Readbacks -> P2 [24..31]. */
        w16(SYS_REG18,   (uint16_t)9u);      /* Boot: EXAKT 9       */
        w16(SYS_REG108,  (uint16_t)0u);
        w16(SYS_STAT28,  (uint16_t)0x0D21u);
        w16(SYS_REG2C,   (uint16_t)0u);     /* NIE getestet         */
        w16(SYS_REG20,   (uint16_t)0u);
        w16(SYS_MB58,    (uint16_t)0u);     /* Boot: MB clear       */
        w16(SYS_FIFO00,  (uint16_t)0x80u);
        w16(SYS_REGB0,   (uint16_t)0x0Cu);
        /* Standard-Arm-Schwanz wie var 43/44 (m53: wedge-frei):  */
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear */
        /* Readbacks (var>=30-Zweig legt sie in P2 [24..31]):     */
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    } else if (variant == 46u) {
        /* v6.39 m58 (FW-Mode 63): KEINE Konfig-Writes am Setup-Edge!
         * Die Boot-Init steht ab v6.39 in gs_init_config ZUR
         * FW-INIT-ZEIT (quiescent, wie der Boot sie anlegt).
         * m57 (00:16) bewies: Setup-Edge-Writes halten, bleiben
         * aber stumm — m58 prueft NUR das Timing. Der Arm hier
         * macht ausschliesslich: Readbacks (hielt die Init von
         * FW-Start bis zum OUT-Setup? Soll [0x18]-Low 09, [0x2c]=0,
         * [0x20]=0, [0x28]=0x0D21) + Standard-Schwanz (m53: wedge-
         * frei). Handler = var-45-Zweig (45||46). */
        s_m38_reg18 = rd16(SYS_REG18);
        s_m38_reg2c = rd16(SYS_REG2C);
        s_m39_reg20 = rd16(SYS_REG20);
        s_m39_reg28 = rd16(SYS_STAT28);
        w16(SYS_MB58, (uint16_t)14u); strobe();
        w16(SYS_EV_LO, (uint16_t)1u);  strobe();
        w16(SYS_EV_HI, (uint16_t)0u);  strobe();
        w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();   /* Stale-Clear */
        s_m44_runs = 0u;
        s_gs_out_seen = 0u;
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
    }
    s_gs_out_var   = variant;
    s_gs_out_pend  = 1u;
    s_gs_out_state = 2u;                     /* v6.2: 2 = OUT-Stage armed  */
    s_gs_out_armed = 1u;
    s_gs_out_wlen  = wlen;
}

static void gs_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;  p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* gs_device_bt_const, MODERN (10 * u32 = 40 B), SJA1000 @ 8 MHz: */
static void gs_reply_bt_const(uint8_t *b) {
    /* v6.1: MAINLINE-Torvalds-gs_usb.c-Layout (Gegenpruefung 15:5x):
     * feature, fclk_can, tseg1_min/max, tseg2_min/max, sjw_max,
     * brp_min/max, brp_inc — NICHT bitrate_max/min (v6.0-Fehler). */
    gs_put_le32(b +  0, 0u);          /* feature = 0 (kein FD/GET_STATE-Bit) */
    gs_put_le32(b +  4, 8000000u);    /* fclk_can = 8 MHz (SJA1000)          */
    gs_put_le32(b +  8, 1u);          /* tseg1_min                          */
    gs_put_le32(b + 12, 16u);         /* tseg1_max                          */
    gs_put_le32(b + 16, 1u);          /* tseg2_min                          */
    gs_put_le32(b + 20, 8u);          /* tseg2_max                          */
    gs_put_le32(b + 24, 4u);          /* sjw_max                            */
    gs_put_le32(b + 28, 1u);          /* brp_min                            */
    gs_put_le32(b + 32, 64u);         /* brp_max                            */
    gs_put_le32(b + 36, 1u);          /* brp_inc (8e6/(64*25) = 5000 min)    */
}

static void gs_ep0_dispatch(void) {
    uint8_t  bm, breq, is_in, is_vendor;
    uint16_t wlen;
    uint8_t  buf[40];
    uint16_t len = 0u;

    do_clear_setup();                 /* bewiesene Reihenfolge (0x2e834)   */
    do_fetch();                       /* Setup -> s_fetch_fifo40            */
    bm    = (uint8_t)(s_fetch_fifo40[0] & 0xFFu);
    breq  = (uint8_t)(s_fetch_fifo40[0] >> 8);
    wlen  = s_fetch_fifo40[3];
    s_gs_last_bm = bm;
    s_gs_last_breq = breq;
    s_gs_last_wlen = wlen;

    is_in     = (uint8_t)(bm & 0x80u);
    is_vendor = (uint8_t)(((bm >> 5) & 3u) == 2u);
    if (!is_vendor || wlen == 0u) {
        s_gs_unknown++;
        s_gs_last_action = 3u;
        return;
    }
    if (is_in) {
        switch (breq) {
        case 4u:  gs_reply_bt_const(buf); len = 40u; break;  /* BT_CONST    */
        case 5u:                                        /* DEVICE_CONFIG  */
            /* v6.1: Mainline-gs_usb.c: {u8 res1..3; u8 icount; u32 sw; hw}
             * = 12 B, icount@3 = Kanalzahl (0 wuerde Probe failen!).   */
            buf[0] = 0u; buf[1] = 0u; buf[2] = 0u;
            buf[3] = 1u;                               /* icount = 1     */
            gs_put_le32(buf + 4, 1u);                  /* sw_version      */
            gs_put_le32(buf + 8, 1u);                  /* hw_version      */
            len = 12u; break;
        case 6u:  gs_put_le32(buf, 0u); len = 4u; break;  /* TIMESTAMP     */
        case 7u:  gs_put_le32(buf, 0u); len = 4u; break;  /* IDENTIFY      */
        case 14u:                                      /* GET_STATE       */
            gs_put_le32(buf, 0u);      /* state = ERROR_ACTIVE              */
            gs_put_le32(buf + 4, 0u);  /* txerr                             */
            gs_put_le32(buf + 8, 0u);  /* rxerr                             */
            len = 12u; break;
        case 16u: gs_put_le32(buf, 0u); len = 4u; break;  /* GET_FILTER    */
        default:
            s_gs_unknown++;
            s_gs_last_action = 3u;
            return;                      /* NAK (Stall geparkt)             */
        }
        if (wlen < len)
            len = wlen;                  /* Host-Request deckelt            */
        do_ep0_in_tx(buf, len);          /* bewiesenes IN-Rezept             */
        s_in_armed = 1u;                 /* Prime-Kette wie --answer (15:27) */
        s_gs_dispatched++;
        s_gs_last_action = 1u;
    } else {
        switch (breq) {
        case 0u:   /* HOST_FORMAT  */ break;
        case 1u:   /* BITTIMING    */ break;
        case 2u:   /* MODE         */ break;
        case 3u:   /* BERR         */ break;
        case 15u:  /* SET_FILTER   */ break;
        default:
            s_gs_unknown++;
            s_gs_last_action = 3u;
            return;
        }
        if (s_gs_out_mode == 1u) {
            /* v6.1 mode 8: PASSIV — kein Commit, keine RAM-Writes.
             * Beweisziel: Zeigt die Engine STALL (0x30d1c-Kette) oder
             * NAK? Engine-RAM-Slots zeigen, ob eigenes Arming lief.    */
            s_gs_out_pend  = 1u;
            s_gs_out_state = 1u;
            s_gs_last_action = 2u;
        } else if (s_gs_out_mode == 2u) {
            /* v6.2 mode 9: OUT-Data-Stage ARMIEREN (Bootcode-Rezept),
             * NICHT sofort quittieren — Status-ZLP erst NACH Daten-
             * Empfang im Poll (unten). */
            gs_arm_out_stage(s_gs_out_var, wlen);
            s_gs_last_action = 2u;
        } else {
            /* v6.0/mode 7: ZLP-Status sofort (OEM 0x30dd8 -> 0x2dbe4(1)) */
            do_ep0_in_tx(buf, 0u);   /* ZLP-Status ([0x38]:=0, Op 4)      */
            s_in_armed = 1u;
            s_gs_zlp++;
            s_gs_last_action = 2u;
        }
    }
}

/* OEM 0x30aec-Semantik (v5.4 exakt): Bitwert an [FPGA+0x30] zurueckschreiben
 * (W1C), STROBE, hi-Bits (0) an [FPGA+0x34], STROBE. */
static void do_clear_setup(void) {
    w16(SYS_EV_LO, (uint16_t)EV_SETUP_BIT);
    strobe();
    w16(SYS_EV_HI, (uint16_t)0u);
    strobe();
    s_clears++;
}

/* ---- v5.5: EP0-RE-ARM = Bit-1-Handler-Replication (fw.dis 0x2e618-0x2e7f4)
 * Laeuft im op-53-Kontext (Main-Loop, Engine zwischen Transfers) — genau
 * wie beim OEM (Bit-1-Handler feuert dort zwischen Transfers).
 * Reihenfolge und Werte 1:1 aus dem Disassembly; pro Write ein Strobe.
 * Gegenueber dem OEM ENTFALLEN (dokumentierte Abweichung):
 *   - [ctx+0x40]:=1, bl 0x2dc48 (ctx-Reset): OEM-RAM-Layout, ctx=0x3acd0
 *     liegt im bss des OEM; 0x2dc48/0x2f510 sind NUR RAM-Zugriffe
 *     (str-Pruefung 2026-12-20) — unsere FW hat dort kein ctx.
 *   - VIC-Teil von 0x30f40 (0xFFFF8000/4/8 := 0x2340/0x3700/0xC071,
 *     dann 0x2343): fuer uns UNBEKANNTE System-Register; unsere FW
 *     nutzt sie nicht (Engine laeuft polling, bewiesen). Der FPGA-Teil
 *     von 0x30f40(0) via 0x2b5f0 wird seit v5.6 ALS SCHRITT 9 repliziert.
 *   - [0x24]:=0 bedingungslos statt gate-gated ([ctx+0x30]): Gate war live
 *     gesetzt (Beweis v5.4: [0x28]=0xBDA1 -> 0xda1-Zweig 0x2e6d4-0x2e6e8),
 *     OEM-Verhalten im Gate-Zweig ist [0x24]:=0 + Strobe.
 *   - bedingter W1C 0x20 (0x2e7fc-0x2e828, nur wenn Event-Bit 5 im
 *     Original-Eventwort): bei uns Bit 5 = 0, OEM wuerde skippen.
 * [0x00]:=0x80 ist KEIN Endzustand: der OEM macht danach Schritt 9
 * ([0x06]:=15, [0x00]-Fixup mit 0x400-Trigger). Die v5-Wedge-Lehre
 * ("[0x00] nie schreiben") bezog sich auf den v5.1-FEHLSCHREIB des
 * Werts 1; s_rearm_step dokumentiert den letzten fertigen Schritt
 * (Wedge-Diagnose, falls 0x53 mitten im Rearm verstummt; 9 = komplett).
 * limit (mode 16..24 = 0x10+N): ReArm nur bis Schritt N — Bisektion
 * ohne Neubau.                                                         */
static uint16_t s_rearms;                  /* KOMPLETTE ReArms (Schritt 9)  */
static uint8_t  s_rearm_step;              /* letzter Schritt (1..9)        */
static uint16_t s_post_rearm[6];           /* ev_lo, ev_hi, [0x08], [0x18],
                                              [0x20], [0xb0] NACH ReArm    */
static uint16_t s_post_rearm_r00;          /* v5.6: [0x00] nach ReArm (Lo-B
                                              in Reply [79])              */

static void rearm_post(void) {
    s_post_rearm[0] = rd16(SYS_EV_LO);
    s_post_rearm[1] = rd16(SYS_EV_HI);
    s_post_rearm[2] = rd16(SYS_REG08);
    s_post_rearm[3] = rd16(SYS_REG18);
    s_post_rearm[4] = rd16(SYS_REG20);
    s_post_rearm[5] = rd16(SYS_REGB0);
    s_post_rearm_r00 = rd16(SYS_FIFO00);
}

static void do_ep0_rearm(uint8_t limit) {
    uint32_t n;
    /* Schritt 1: W1C ev bit 1 (OEM 0x2e628-0x2e640) */
    s_rearm_step = 1u;
    w16(SYS_EV_LO, (uint16_t)1u);
    strobe();
    w16(SYS_EV_HI, (uint16_t)0u);
    strobe();
    if (limit == 1u) { rearm_post(); return; }
    /* Schritt 2: 0x30648-Register-Cleanups (0x30658-0x30698) */
    s_rearm_step = 2u;
    w16(SYS_STAT28, (uint16_t)(rd16(SYS_STAT28) & 0x0FFFu));  /* low 12 Bit  */
    strobe();
    w16(SYS_REG2C, (uint16_t)(rd16(SYS_REG2C) & 0xFC00u));
    strobe();
    if (limit == 2u) { rearm_post(); return; }
    /* Schritt 3: 0x30648 Pass 1 — Slot-Flush (0x306ac-0x30788):
     * [0x58]:=14, S; je Slot N=2..15: [0x58]:=N, S, [0x08]:=0, S,
     * [0x58]:=14, S. (Das fuehrende 14 vor Slot 2 = 0x306ac; das
     * nachlaufende 14 nach Slot 15 = 0x3078c, das zugleich Pass 2
     * eroeffnet.) */
    s_rearm_step = 3u;
    w16(SYS_MB58, (uint16_t)14u);
    strobe();
    for (n = 2u; n <= 15u; n++) {
        w16(SYS_MB58, (uint16_t)n);
        strobe();
        w16(SYS_REG08, (uint16_t)0u);
        strobe();
        w16(SYS_MB58, (uint16_t)14u);
        strobe();
    }
    if (limit == 3u) { rearm_post(); return; }
    /* Schritt 4: 0x30648 Pass 2 — Slot-Reset mit Commit 16 (0x3078c-0x30a58):
     * Slot 2: [0x58]:=2, S, [0x10]:=0, S, [0x50]:=16, S
     *   (fuehrendes [0x58]:=14 kam als Pass-1-Nachlauf, 0x3078c)
     * Slots 3..15: [0x58]:=14, S, [0x58]:=N, S, [0x08]:=0, S, [0x50]:=16, S */
    s_rearm_step = 4u;
    w16(SYS_MB58, (uint16_t)2u);
    strobe();
    w16(SYS_CTRL10, (uint16_t)0u);               /* 0x307a8: [0x10]:=0        */
    strobe();
    w16(SYS_STAT50, (uint16_t)16u);
    strobe();
    for (n = 3u; n <= 15u; n++) {
        w16(SYS_MB58, (uint16_t)14u);
        strobe();
        w16(SYS_MB58, (uint16_t)n);
        strobe();
        w16(SYS_REG08, (uint16_t)0u);
        strobe();
        w16(SYS_STAT50, (uint16_t)16u);
        strobe();
    }
    if (limit == 4u) { rearm_post(); return; }
    /* Schritt 5: EP-Config (OEM 0x2e658-0x2e6c8) */
    s_rearm_step = 5u;
    w16(SYS_REG18, (uint16_t)0x89u);             /* 0x2e660 */
    strobe();
    w16(SYS_REG108, (uint16_t)0u);               /* 0x2e670 */
    strobe();
    w16(SYS_REG24, (uint16_t)0u);                /* 0x2e690, gate-Zweig      */
    strobe();
    w16(SYS_REG20, (uint16_t)0x54u);             /* 0x2e6a0 */
    strobe();
    w16(SYS_EV_LO, (uint16_t)0u);                /* 0x2e6b4: [0x30]:=0       */
    strobe();
    w16(SYS_EV_HI, (uint16_t)0u);                /* 0x2e6c0: [0x34]:=0       */
    strobe();
    if (limit == 5u) { rearm_post(); return; }
    /* Schritt 6: [0x28]/[0x2c]/[0xb0] (OEM 0x2e6cc-0x2e720) */
    s_rearm_step = 6u;
    w16(SYS_STAT28, (uint16_t)0x0DA1u);          /* 0x2e6e8, gate gesetzt     */
    strobe();
    w16(SYS_REG2C, (uint16_t)0u);                /* 0x2e6fc */
    strobe();
    w16(SYS_REGB0, (uint16_t)14u);               /* 0x2e714 */
    strobe();
    if (limit == 6u) { rearm_post(); return; }
    /* Schritt 7: Mailbox-Kommandofolge (OEM 0x2e724-0x2e7e0):
     * (0,14,32)+16, (14,0)+16, (14,1)+16 — endet im IN-Modus. */
    s_rearm_step = 7u;
    w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e728 */
    strobe();
    w16(SYS_MB58, (uint16_t)14u);                /* 0x2e738 */
    strobe();
    w16(SYS_MB58, (uint16_t)32u);                /* 0x2e748 */
    strobe();
    w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e760 */
    strobe();
    w16(SYS_MB58, (uint16_t)14u);                /* 0x2e78c */
    strobe();
    w16(SYS_MB58, (uint16_t)0u);                 /* 0x2e7a0 */
    strobe();
    w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7ac */
    strobe();
    w16(SYS_MB58, (uint16_t)14u);                /* 0x2e7b8 */
    strobe();
    w16(SYS_MB58, (uint16_t)1u);                 /* 0x2e7c8 */
    strobe();
    w16(SYS_STAT50, (uint16_t)16u);              /* 0x2e7d4 */
    strobe();
    if (limit == 7u) { rearm_post(); return; }
    /* Schritt 8: [0x00]:=0x80 (OEM 0x2e7e8) — TRANSIENT, KEIN Endzustand! */
    s_rearm_step = 8u;
    w16(SYS_FIFO00, (uint16_t)0x80u);
    strobe();
    if (limit == 8u) { rearm_post(); return; }
    /* Schritt 9 (v5.6, NEU nach dem 14:24-Wedge): OEM 0x30f40(0) → 0x2b5f0,
     * FPGA-Anteil (VIC-Anteil entfallen, siehe Blockkommentar oben):
     *   [FPGA+0x06] := 15                       (0x2b608)
     *   [FPGA+0x00] := (rd16 & 0x33E) | 0x400   (0x2b620 — Trigger-Bit 10)
     *   [FPGA+0x00] := (rd16 & 0x33E)           (Tail 0x28a44 — Steady-State;
     *                                             OEM liest EINMAL vor dem
     *                                             0x400-Write und verwendet
     *                                             den Maskenwert dann zweimal)
     * KEINE Strobes in diesem Teil — der OEM macht hier keine ([0x00]-
     * Writes committen nachweislich autonom, v5.1-Lehre). Ohne diesen
     * Schritt blieb der Engine in [0x00]=0x80 haengen: Bulk tot, EP0
     * lebte — exakt das 14:24-Wedge-Bild. */
    s_rearm_step = 9u;
    w16(SYS_REG06, (uint16_t)15u);
    {
        uint16_t v00 = rd16(SYS_FIFO00);
        w16(SYS_FIFO00, (uint16_t)((v00 & 0x033Eu) | 0x0400u));
        w16(SYS_FIFO00, (uint16_t)(v00 & 0x033Eu));
    }
    s_rearms++;
    rearm_post();
}

/* v6.18 m34: 0x39f0-Reset-Konfig EINMAL zur FW-INIT-Zeit (erster
 * ep0_probe_poll-Aufruf, VOR jeglichem USB-Traffic des Hosts — wie
 * der Bootcode-Reset-Handler ab Reset). Beweis im Reply: s_fetches
 * steigt um 3 (fetch(0x20), fetch(0), fetch(1)), P1-fetch_fcnt =
 * letzter Fetch, live [0x28] (aux r28) = 0x0D21 wenn Init haelt.  */
static void gs_init_config(void) {
    /* v6.39 m58: BOOT-INIT-EXAKT (bc_full 0x10032c4) ZUR FW-INIT-ZEIT,
     * VOR jeglichem Host-Transfer — wie der Boot sie anlegt. m57
     * (00:16) bewies: Am Setup-Edge geschrieben HAELT die Sequenz,
     * bleibt aber stumm. m58 testiert das TIMING ([0x18]:=9 EXAKT,
     * [0x2c]:=0, [0x58]:=0 vor dem ersten Transfer). Danach
     * UNVERAENDERT die seit m34 (fw=22) bewaehrte 0x39f0/0x3c20-
     * Zusatzkette (Transport-Baseline, P1 fetches=3). */
    w16(SYS_REG18,  (uint16_t)9u);      strobe();  /* Boot: EXAKT 9        */
    w16(SYS_REG108, (uint16_t)0u);      strobe();  /* Boot                 */
    w16(SYS_STAT28, (uint16_t)0x0D21u); strobe();  /* Boot + 0x39f0        */
    w16(SYS_REG2C,  (uint16_t)0u);      strobe();  /* Boot: erstmals Init  */
    w16(SYS_REG20,  (uint16_t)0x0000u); strobe();  /* Boot + 0x39f0        */
    w16(SYS_MB58,   (uint16_t)0u);      strobe();  /* Boot: MB clear       */
    w16(SYS_FIFO00, (uint16_t)0x80u);   strobe();  /* Boot: Trigger        */
    w16(SYS_REGB0,  (uint16_t)0x0Cu);   strobe();  /* Boot                 */
    w16(SYS_FCNT,   (uint16_t)0x051Cu); strobe();  /* 0x3c20                */
    w16(SYS_MB58, (uint16_t)14u); strobe();        /* fetch(0x20) Setup-Slot*/
    w16(SYS_MB58, (uint16_t)0x20u); strobe();
    s_fetches++;
    w16(SYS_CTRL10, (uint16_t)8u);   strobe();     /* [0x10]:=8             */
    w16(SYS_MB58, (uint16_t)14u); strobe();        /* fetch(0)             */
    w16(SYS_MB58, (uint16_t)0u);  strobe();
    s_fetches++;
    w16(SYS_REG08, (uint16_t)0x40u); strobe();     /* Slot 0: 0x40/8/Op16   */
    w16(SYS_CTRL10, (uint16_t)8u);   strobe();
    w16(SYS_STAT50, (uint16_t)0x10u); strobe();
    w16(SYS_MB58, (uint16_t)14u); strobe();        /* fetch(1)              */
    w16(SYS_MB58, (uint16_t)1u);  strobe();
    s_fetches++;
    w16(SYS_REG08, (uint16_t)0x40u); strobe();     /* Slot 1: 0x40/8/Op16   */
    w16(SYS_CTRL10, (uint16_t)8u);   strobe();
    w16(SYS_STAT50, (uint16_t)0x10u); strobe();
    w16(SYS_FIFO00, (uint16_t)0x80u); strobe();    /* Trigger [0x00]:=0x80  */
    w16(SYS_REG108, (uint16_t)0u);    strobe();    /* 0x39f0                */
    w16(SYS_REGB0,  (uint16_t)0x0Cu); strobe();    /* 0x39f0                */
    s_fetch_fcnt = rd16(SYS_FCNT);
}

void ep0_probe_poll(void) {
    static uint8_t s_init_done = 0u;
    uint32_t lo = rd16(SYS_EV_LO);
    uint32_t hi = rd16(SYS_EV_HI);
    uint32_t comb = lo | (hi << 16);
    uint32_t setup_edge;
    uint32_t in_edge;

    s_seq++;
    if (!s_init_done) {          /* v6.18 m34: Init-Konfig einmalig */
        s_init_done = 1u;
        gs_init_config();
    }
    if (comb == s_last_comb)
        return;                              /* nichts zu tun (Normalfall) */
    setup_edge = ((comb & EV_SETUP_BIT) && !(s_last_comb & EV_SETUP_BIT)) ? 1u : 0u;
    in_edge    = ((comb & 0x800u) && !(s_last_comb & 0x800u)) ? 1u : 0u;
    if (setup_edge)
        s_setup_seen++;
    s_ev_changes++;
    s_last_comb = comb;
    snap_take(setup_edge);

    /* v6.2 mode 9: OUT-Data-Stage. Wenn Bit 0x20 (Datenpaket angekommen,
     * Bootcode Bit-0x20-Handler file 0x3c20) gesetzt ist: FIFO [0x40]
     * lesen ( Halbwoerter, Bootcode-Reader 0x5954), W1C 0x20, Fetch 14
     * re-armen, dann Status-ZLP IN (do_ep0_in_tx, len 0). */
    if (s_gs_out_armed && s_gs_out_var >= 33u) {
        if (s_gs_out_var == 41u) {
            /* v6.32 m52 (var 41): SLOT-0-COUNT-PROBE. m51 (23:15, GELB):
             * Deferred-Pop zu spaet — fcnt 8 (Event) -> 0 (P2, nach
             * Transfer-Abort), Mode-57-Pop las mit np=0 NICHTS lesen.
             * AUSSENDEM (Code-Review 23:3x): Das Reply-fifo40-Feld ist
             * der RAM-CACHE s_fetch_fifo40 (Dispatch-Fetch am Setup-
             * Edge), KEIN Live-[0x40]-Lesen zur 0x53-Zeit! m52 liest
             * wie m48 (bewiesen wedge-frei) die Kette, aber mit
             * SLOT 0 (Bootcode: OUT-Daten-Slot) statt Slot 2:
             * out_fcnt im Reply = COUNT von SLOT 0.
             *   4  = GRUEN-KEY: EP0-OUT-DATEN (4 B) LIEGEN IN SLOT 0!
             *   0  = Slot 0 leer (Daten nicht empfangen?).
             *   8  = Slot 0 spiegelt das Setup (wie Slot 2).
             * OEM-Decode-Update (fw.dis 0x2e2b8+): Der 0x1000-Service
             * poppt in einen XLCMD-Puffer (base+0x4c+ctx[0xd4], 8er-
             * Unroll, Byte-Tail bei fcnt&1) und dispatcht danach auf
             * das ERSTE Byte (18 = 0x12 = XLCMD-Cmd!) — der Service
             * ist der BULK-XLCMD-Empfaenger, Slot 2 = Bulk-Daten.  */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C     */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c */
                w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch   */
                w16(SYS_MB58, (uint16_t)0u);       strobe();  /* SLOT 0  */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290 */
            }
        } else if (s_gs_out_var == 42u) {
            /* v6.34 m54: SLOT-2-LIVE-COUNT. Beweislage: m48 (diese
             * Kette, Slot 2) lief clean mit fcnt=8 am Event; m52/m53:
             * Slot 0 IMMER 0 (auch Bulk-Pakete zaehlen dort nie).
             * m53-POLL: 0x1000 latcht NUR auf Bulk-Pakete (Poll-
             * Artefakt, Cap 3), die EP0-Data-Stage feuert KEIN Bit.
             * Letzte offene Tuere: Setup UND Bulk landen in Slot 2 —
             * wenn die Engine die OUT-Daten annaeme, waeren sie hier.
             * Der Handler haelt Slot 2 selektiert; der py-Poller
             * liest [0x38] LIVE: +4 anhaltend = DATEN IN SLOT 2
             * (Hidden-ACK!) → m55 Leserezept; flach 3 s lang =
             * NAK final (beide Slots live leer). */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C     */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c */
                w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch   */
                w16(SYS_MB58, (uint16_t)2u);       strobe();  /* SLOT 2  */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290 */
            }
        } else if ((s_gs_out_var == 43u) || (s_gs_out_var == 44u)) {
            /* v6.35 m55: BOOT-DATEN-EVENT-OBSERVER. Der Bootcode
             * signalisiert EP0-OUT-Daten per 0x400 ([0x34]) bzw.
             * 0x20 ([0x30]) — in HUNDERTEN Haupt-FW-Laeufen latchten
             * beide NIE (m53: 20 Live-Proben). Wenn das Idle-Boot-
             * Profil wirkt, MUSS eines feuern. Reaktion exakt wie
             * Bootcode 0x4424 (KEIN FIFO-Lesen — m47/m50-Wedge!):
             * W1C beider Bits, fetch(14)+SLOT 0, fcnt, bei fcnt!=0
             * Op16 (Completion → Status-Stage-ACK → GRUEN). Das ist
             * der erste Handler, der den Transfer VOLLSTAENDIG machen
             * koennte. 0x1000 bleibt Bulk-Poll-Pfad (Cap 3, m53
             * bewiesen harmlos), zaehlt Slot 0 LIVE. */
            if (((hi & 0x400u) != 0u) || ((lo & 0x20u) != 0u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x20u);  strobe();
                w16(SYS_EV_HI, (uint16_t)0x400u); strobe();
                w16(SYS_MB58, (uint16_t)14u);    strobe();
                w16(SYS_MB58, (uint16_t)0u);     strobe();
                s_gs_out_seen = 1u;
                s_gs_out_state = 3u;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();
                if (fcnt != 0u) {
                    w16(SYS_STAT50, (uint16_t)16u); /* Op16 Completion */
                    strobe();
                    s_gs_zlp++;
                }
            }
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C     */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c */
                w16(SYS_MB58, (uint16_t)14u);     strobe();  /* Fetch   */
                w16(SYS_MB58, (uint16_t)0u);      strobe();  /* SLOT 0  */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290 */
            }
        } else if ((s_gs_out_var == 45u) || (s_gs_out_var == 46u)) {
            /* v6.38 m57: BOOT-INIT-OBSERVER. Decode-Korrektur
             * (bc_full-Pump 0x10033b0): 0x400/0x20/0x800 sind
             * [0x30]-Bits (Boot testet NUR ev_lo-Masken, der
             * Boot-Handler W1C't an [0x30] — die alte [0x34]-
             * Zuordnung war falsch, funktionslos da nie gelatcht).
             * 0x400 = OUT-DATEN (Boot-Handler 0x1004424:
             * fetch(0)/Slot 0/fcnt/Op16-Completion), 0x800 =
             * BOOT-Setup-Bit: Verschiebt die exakte Boot-Init
             * ([0x18]:=9, [0x2c]:=0) das Event-Mapping, wandert
             * SETUP dorthin — Latch als Marker (data[0]:=0xA0,
             * state 5), W1C, KEIN Verarbeitungsversuch (py sieht
             * 110 beim Setup + Marker = Mapping-Beweis). Reaktion
             * auf 0x400/0x20 exakt wie 0x1004424: W1C [0x30],
             * fetch(14)+SLOT 0, fcnt, bei fcnt!=0 Op16
             * (Completion -> Status-ACK -> GRUEN). KEIN FIFO-Lesen
             * (m47/m50-Wedge-Lehre!). 0x1000-S0-Kette Cap 3. */
            if (((lo & 0x400u) != 0u) || ((lo & 0x20u) != 0u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x400u);  strobe();
                w16(SYS_EV_LO, (uint16_t)0x20u);   strobe();
                w16(SYS_EV_LO, (uint16_t)0x800u);  strobe();
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();
                w16(SYS_MB58, (uint16_t)14u);      strobe();
                w16(SYS_MB58, (uint16_t)0u);       strobe();
                s_gs_out_seen = 1u;
                s_gs_out_state = 3u;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();
                if (fcnt != 0u) {
                    w16(SYS_STAT50, (uint16_t)16u); /* Op16        */
                    strobe();
                    s_gs_zlp++;
                }
            }
            if (((lo & 0x800u) != 0u) && (s_gs_out_state != 3u)) {
                w16(SYS_EV_LO, (uint16_t)0x800u); strobe();
                s_gs_out_seen = 1u;
                s_gs_out_state = 5u;           /* 5 = Setup-Shift  */
                if (s_gs_out_data[0] == 0u) s_gs_out_data[0] = 0xA0u;
            }
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();
                w16(SYS_MB58, (uint16_t)14u);     strobe();
                w16(SYS_MB58, (uint16_t)0u);      strobe();
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();
            }
        } else if (s_gs_out_var == 38u) {
            /* v6.30 m50 (var 38): ONE-SHOT-POP. m48 (23:02): GELB-KEY —
             * Fetch#2/Slot2/fcnt-Strobe wedge-frei, fcnt=8, KEIN Wedge;
             * der FIFO-Pop ist der m47-Wedge-Verdaechtige. OEM-Decode
             * (0x2e2b8+): Pop = fcnt/2 Halfwords via ldrh [0x2000040],
             * KEIN Strobe — identisch zu m47. Neue These fuer den m47-
             * Wedge: MULTI-FEUER-UNDERFLOW — der Pop rueckt die Engine
             * vor, 0x1000 relatcht, Feuer 2/3 poppen den leerer werdenden
             * FIFO leer → Underflow-Wedge. m50 poppt NUR AM ERSTEN FEUER
             * (Guard: s_gs_out_seen==0, Arm resettet seen), Folge-Feuer
             * laufen als reine m48-Kette. m48-P2 zeigte das SETUP-PAKET
             * im FIFO (0140 0004 0000 0004) — Erwartung 1. Feuer:
             * data=40010400 (Setup-Echo); efbe0000 = direkt GRUEN-KEY. */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                uint16_t hw[4];
                uint16_t i;
                uint16_t n;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C     */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c */
                w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch   */
                w16(SYS_MB58, (uint16_t)2u);       strobe();  /* SLOT 2  */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290 */
                if ((fcnt != 0u) && (s_gs_out_seen == 0u)) {
                    /* ONE-SHOT: nur 1. Feuer, OEM-maessig fcnt/2 HW   */
                    n = (uint16_t)(fcnt >> 1);
                    if (n > 4u) n = 4u;
                    if (n > 0u) {
                        for (i = 0; i < n; i++)
                            hw[i] = rd16(SYS_FIFO40);
                        for (i = 0; i < 4u; i++)
                            s_gs_out_data[i] = 0u;
                        if (n >= 1u) {
                            s_gs_out_data[0] = (uint8_t)(hw[0] & 0xFFu);
                            s_gs_out_data[1] = (uint8_t)(hw[0] >> 8);
                        }
                        if (n >= 2u) {
                            s_gs_out_data[2] = (uint8_t)(hw[1] & 0xFFu);
                            s_gs_out_data[3] = (uint8_t)(hw[1] >> 8);
                        }
                        s_gs_out_seen = 1u;   /* Pop gelaufen (One-Shot) */
                        s_gs_out_state = 3u;  /* 3 = Daten/Pop gesehen   */
                    }
                }
            }
        } else if (s_gs_out_var == 37u || s_gs_out_var == 39u) {
            /* v6.29 m48 (var 37): READ-KETTE BIS FCNT, KEIN FIFO-POP.
             * m47 (22:59): WEDGE (0x53 nach dem Transfer still) — die
             * READ-Kette wedgt, NICHT der Arm (m46: W1C-only clean).
             * m48 laesst als EINZIGEN Schritt den FIFO-Leseschritt weg:
             *   Wedge bleibt    → Quelle in [0x34]:=0 / Fetch#2 /
             *                     Slot 2 / fcnt-Strobe → m49 bisektiert
             *                     weiter ([0x34]+Fetch ohne Slot).
             *   Clean + fcnt!=0 → Slot 2 ZAEHLT die Daten, der FIFO-POP
             *                     ist der Wedge-Verdaechtige → m50 =
             *                     POP-Fix (z.B. Engine-Re-Init davor).
             *   Clean + fcnt==0 → Slot 2 liefert keine Zahl → Slot-
             *                     These pruefen (Slot 0? ev-Bit 2?).  */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C     */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c */
                w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch   */
                w16(SYS_MB58, (uint16_t)2u);       strobe();  /* SLOT 2  */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290 */
            }
        } else if (s_gs_out_var == 35u) {
            /* v6.26 m45: COUNT-ONLY-OBSERVER. Auf frisches 0x1000 NUR
             * W1C + Zaehler — KEIN Fetch, KEIN Slot, KEIN Op16, KEIN
             * FIFO-Lesen. dispatched im Reply = Anzahl 0x1000-Events
             * seit dem Arm (Cap 3). Wedge kann hier NUR vom Arm/W1C
             * kommen — genau das ist die Bisektionsfrage.              */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();
                s_m44_runs++;
                s_gs_dispatched++;
            }
        } else if (s_gs_out_var == 36u) {
            /* v6.28 m47 (var 36): DATENPFAD OHNE COMPLETION. m46-Befund
             * (22:55): dispatched=1, KEIN Wedge, 110 — der m44-Wedge kam
             * aus der SERVICE-Sequenz, nicht aus Arm/W1C. m47 addiert
             * NUR die READ-Schritte des OEM-Service (0x2e238): W1C 0x1000,
             * [0x34]:=0, Fetch 14, SLOT 2, fcnt=[0x38] — und fuer fcnt!=0
             * den FIFO-Leseschritt [0x40] (OEM 0x2e2b8+, Bootcode-Reader
             * 0x5954: Halbwoerter). BEWUSST WEG: Op16 (Completion) = der
             * m48-Schritt. Bisektionsfragen:
             *   Wedge → Fetch/Slot/FIFO ist die Quelle (m48 weiter
             *     bisektieren, z.B. ohne Slot 2 / ohne FIFO-Pop).
             *   KEIN Wedge + data=efbe0000 + out_seen=1 → EP0-OUT-DATEN
             *     LIVE GELESEN, nur Completion fehlt → m48 = Op16 → ACK.
             *   KEIN Wedge + fcnt==0 → Slot-2-These pruefen (Daten in
             *     anderem Slot? ev-Bit 2 (0x4) aus m46 beobachten!).     */
            if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
                uint16_t fcnt;
                uint16_t hw[4];
                uint16_t i;
                uint16_t n;
                w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C      */
                w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c  */
                w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch    */
                w16(SYS_MB58, (uint16_t)2u);       strobe();  /* SLOT 2   */
                s_m44_runs++;
                s_gs_dispatched++;
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                strobe();                                    /* 0x2e290  */
                if (fcnt != 0u) {
                    /* OUT-DATEN lesen — aber KEIN Op16 (m48)!          */
                    n = (uint16_t)((fcnt + 1u) >> 1);
                    if (n > 4u) n = 4u;
                    for (i = 0; i < n; i++)
                        hw[i] = rd16(SYS_FIFO40);
                    for (i = 0; i < 4u; i++)
                        s_gs_out_data[i] = 0u;
                    if (n >= 1u) {
                        s_gs_out_data[0] = (uint8_t)(hw[0] & 0xFFu);
                        s_gs_out_data[1] = (uint8_t)(hw[0] >> 8);
                    }
                    if (n >= 2u) {
                        s_gs_out_data[2] = (uint8_t)(hw[1] & 0xFFu);
                        s_gs_out_data[3] = (uint8_t)(hw[1] >> 8);
                    }
                    s_gs_out_seen = 1u;   /* BEWEIS: OUT-Daten gelesen! */
                    s_gs_out_state = 3u;  /* 3 = Daten gesehen           */
                }
            }
        } else if ((((lo | hi) & 0x1000u) != 0u) && (s_m44_runs < 3u)) {
            /* v6.24 m43/m44: 0x1000-DATEN-EVENT-SERVICE (fw.dis
             * 0x2e238+). Der OEM bedient EP0-OUT-Daten ueber Event-
             * Bit 0x1000 — unser bisheriger Trigger (0x20/0x400)
             * feuerte NIE (out_seen=0 in allen m-Laeufen). Sequenz
             * instruktionsgenau, Strobes im CONFIG-Fenster (anders
             * als beim Arm):
             *   [0x30]:=0x1000 W1C, S; [0x34]:=0, S (0x30b4c); dann
             *   [0x58]:=14 Fetch, S; [0x58]:=2 SLOT 2, S; fcnt=
             *   [0x38], S; fcnt==0 → [0x50]:=16 Op16 (Status-Stage);
             *   fcnt!=0 → FIFO [0x40] lesen = DIE OUT-DATEN.        */
            uint16_t fcnt;
            uint16_t hw[4];
            uint16_t i;
            uint16_t n;
            w16(SYS_EV_LO, (uint16_t)0x1000u); strobe();  /* W1C 0x1000 */
            w16(SYS_EV_HI, (uint16_t)0u);      strobe();  /* 0x30b4c    */
            w16(SYS_MB58, (uint16_t)14u);      strobe();  /* Fetch      */
            w16(SYS_MB58, (uint16_t)2u);       strobe();  /* SLOT 2     */
            s_m44_runs++;
            s_gs_dispatched++;               /* Service-Laeufe im Reply */
            fcnt = rd16(SYS_FCNT);
            s_gs_out_fcnt = fcnt;
            strobe();                                     /* 0x2e290     */
            if (fcnt == 0u) {
                /* Status-Stage / Completion (OEM 0x2e298): Op16       */
                w16(SYS_STAT50, (uint16_t)0x10u);
                strobe();
                s_gs_zlp++;                 /* Completion-Zaehler   */
            } else {
                /* OUT-DATEN: FIFO [0x40] lesen (OEM 0x2e2b8+: kopiert
                 * fcnt Bytes in den ctx-Puffer; wir behalten max 8 B). */
                n = (uint16_t)((fcnt + 1u) >> 1);
                if (n > 4u) n = 4u;
                for (i = 0; i < n; i++)
                    hw[i] = rd16(SYS_FIFO40);
                for (i = 0; i < 4u; i++)
                    s_gs_out_data[i] = 0u;
                if (n >= 1u) {
                    s_gs_out_data[0] = (uint8_t)(hw[0] & 0xFFu);
                    s_gs_out_data[1] = (uint8_t)(hw[0] >> 8);
                }
                if (n >= 2u) {
                    s_gs_out_data[2] = (uint8_t)(hw[1] & 0xFFu);
                    s_gs_out_data[3] = (uint8_t)(hw[1] >> 8);
                }
                s_gs_out_seen = 1u;            /* BEWEIS: Daten da!    */
                s_gs_out_state = 3u;           /* 3 = Daten gesehen    */
            }
        }
    } else if (s_gs_out_armed) {
        if ((s_gs_out_var >= 21u) ?
            ((((lo | hi) & 0x20u) != 0u) ||
             (((lo | hi) & 0x400u) != 0u)) :
            ((lo & 0x20u) ||
             ((lo & 0x400u) && (s_gs_out_var >= 9u)))) {  /* v6.14: var 21
            beobachtet BEIDE Halbwoerter — Decode-Runde 19: der Bootcode
            cleart 0x400 via [0x34] (0x446c), 0x20 via [0x30] (0x3cec);
            das Daten-Event kann in [0x30] ODER [0x34] latchen.
            v6.6: 0x400 =
            OUT-Daten-Event der HAUPT-FW (Decode 0x2f26c/0x30dd8), 0x20
            = Bootcode-Event — beide beobachten.                        */
            uint16_t n = (uint16_t)((s_gs_out_wlen + 1u) >> 1);
            uint16_t hw[4];
            uint16_t i;
            uint16_t fcnt = 0u;        /* v6.14: auch var 21 braucht fcnt */
            if (s_gs_out_var >= 21u) {
                /* v6.14 m30: BOOTCODE 0x4424 — fetch SLOT 0 (OUT-Daten-
                 * Slot), fcnt = [0x38]. Re-Arm Op16@Slot0 nur wenn
                 * fcnt!=0 (genau wie 0x4450-0x4460).                     */
                w16(SYS_MB58, (uint16_t)14u);
                strobe();
                w16(SYS_MB58, (uint16_t)0u);
                strobe();
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                if (fcnt < n)
                    n = (uint16_t)((fcnt + 1u) >> 1);
            } else if (s_gs_out_var >= 11u && s_gs_out_var != 20u) {
                /* v6.8: OEM-Slot-2-Empfangsmuster (0x2e260-0x2e2a0):
                 * FETCH vor dem Lesen: [0x58]:=14, S, [0x58]:=32, S
                 * laedt Bytecount des Empfangsslots 0x20 nach [0x38]
                 * und die Daten in den FIFO [0x40]. fcnt bestimmen.   */
                uint16_t fcnt;
                w16(SYS_MB58, (uint16_t)14u);
                strobe();
                w16(SYS_MB58, (uint16_t)32u);
                strobe();
                fcnt = rd16(SYS_FCNT);
                s_gs_out_fcnt = fcnt;
                if (fcnt < n)
                    n = (uint16_t)((fcnt + 1u) >> 1);
            }
            if (n > 4u) n = 4u;
            for (i = 0; i < n; i++)
                hw[i] = rd16(SYS_FIFO40);
            for (i = 0; i < 4u; i++)
                s_gs_out_data[i] = 0u;
            if (n >= 1u) {
                s_gs_out_data[0] = (uint8_t)(hw[0] & 0xFFu);
                s_gs_out_data[1] = (uint8_t)(hw[0] >> 8);
            }
            if (n >= 2u) {
                s_gs_out_data[2] = (uint8_t)(hw[1] & 0xFFu);
                s_gs_out_data[3] = (uint8_t)(hw[1] >> 8);
            }
            if (s_gs_out_var >= 21u) {
                /* v6.14 m30: BOOTCODE 0x4424-Reihenfolge — ERST Op16-
                 * Re-Arm (nur wenn fcnt!=0), DANN W1C, und zwar im
                 * Halbwort wo das Bit latchte ([0x34]-W1C ist NEU,
                 * 0x446c). KEIN [0x34]:=0-Blind-Write.                  */
                if (fcnt != 0u) {
                    w16(SYS_STAT50, (uint16_t)0x10u); /* Op16 @ SLOT 0  */
                    strobe();
                }
                if (lo & 0x20u) {
                    w16(SYS_EV_LO, (uint16_t)0x20u);
                    strobe();
                }
                if (lo & 0x400u) {
                    w16(SYS_EV_LO, (uint16_t)0x400u);
                    strobe();
                }
                if (hi & 0x20u) {
                    w16(SYS_EV_HI, (uint16_t)0x20u);
                    strobe();
                }
                if (hi & 0x400u) {
                    w16(SYS_EV_HI, (uint16_t)0x400u); /* Bootcode 0x446c */
                    strobe();
                }
            } else if (lo & 0x20u) {
                w16(SYS_EV_LO, (uint16_t)0x20u);  /* W1C 0x20            */
                strobe();
            }
            if (s_gs_out_var < 21u && lo & 0x400u) {
                w16(SYS_EV_LO, (uint16_t)0x400u); /* W1C 0x400 (0x2f274)*/
                strobe();
                w16(SYS_EV_HI, (uint16_t)0u);      /* OEM 0x30b4c        */
                strobe();
            } else if (s_gs_out_var < 21u) {
                w16(SYS_EV_HI, (uint16_t)0u);
                strobe();
            }
            if (s_gs_out_var == 20u || s_gs_out_var >= 21u) {
                /* v6.13 m29 / v6.14 m30: Status-Prime wie OEM 0x2f2e8:
                 * Rezept A mit r0=0 = SLOT 0 (Op 2 = IN-Commit).
                 * KEIN Soft-ZLP — die Engine liefert den Status-IN. */
                w16(SYS_MB58, (uint16_t)14u); strobe();
                w16(SYS_MB58, (uint16_t)0u);  strobe();
                w16(SYS_STAT50, (uint16_t)2u); strobe();
            } else if (s_gs_out_var == 19u) {
                /* v6.12 m28: REZEPT A VERZOEGERT — erst NACH den
                 * OUT-Daten (FIFO gelesen, W1C gemacht): 14,
                 * [0x58]:=1, Op 2 (Status-Prime 0x30dd8).        */
                w16(SYS_MB58, (uint16_t)14u); strobe();
                w16(SYS_MB58, (uint16_t)1u);  strobe();
                w16(SYS_STAT50, (uint16_t)2u); strobe();
            } else if (s_gs_out_var < 3u) {
                w16(SYS_MB58, (uint16_t)14u);    /* Re-Arm nur v6.2/3-Stil  */
                strobe();
            }   /* OEM-faithful (v6.4, fw 0x2e7fc): NUR W1C 0x20         */
            if (s_gs_out_var < 3u || (s_gs_out_var >= 6u && s_gs_out_var != 9u
                                     && s_gs_out_var != 19u
                                     && s_gs_out_var != 20u
                                     && s_gs_out_var < 21u)) {
                /* v6.5/v6.6: var 6..8, 10 = Status-ZLP IN (Host liest 0 B).
                 * var 9: Status war am Setup geprimet (Op 2) — kein ZLP. */
                static uint8_t zbuf[4];
                do_ep0_in_tx(zbuf, 0u);      /* Status-ZLP IN              */
            }
            s_in_armed = 1u;
            s_gs_zlp++;
            s_gs_out_armed = 0u;
            s_gs_out_seen = 1u;
            s_gs_out_pend  = 0u;
            s_gs_out_state = 3u;             /* v6.2: 3 = Daten gesehen   */
        }
    }

    /* v5.8: IN-PRIME (OEM 0x2f2b0-Block, dekodiert 15:0x): Wenn der
     * Engine nach unserem IN-Rezept (Op 4) Bit 0x800 latcht (v5.4-
     * Beweis: answers=1, mb50=0, Bit 0x800 NEU), reagiert der OEM mit:
     *   [0x30]:=0x800 + S, [0x34]:=0 + S            (W1C, OEM 0x30aec)
     *   [0x58]:=14 + S, [0x58]:=0 + S, [0x50]:=2 + S (OEM 0x2dbe4, r0=0)
     * Der Commit 2 verfuettert dem Engine die IN-Daten (Op-4-Puffer) fuer
     * das Data-Stage des Hosts. ctx-Zustaende (0x2f2e8-0x2f320) und
     * 0x16184/0x30e78 sind NUR RAM/IRQ-Lock (str-Pruefung), entfallen.
     * OHNE diesen Schritt lieferte der Engine keine IN-Daten (v5.4). */
    if (s_in_armed && in_edge) {
        s_in_armed = 0u;
        w16(SYS_EV_LO, (uint16_t)0x0800u);
        strobe();
        w16(SYS_EV_HI, (uint16_t)0u);
        strobe();
        w16(SYS_MB58, (uint16_t)14u);
        strobe();
        w16(SYS_MB58, (uint16_t)0u);
        strobe();
        w16(SYS_STAT50, (uint16_t)2u);
        strobe();
    }

    /* Stage 2: EIN Mailbox-14-Fetch pro 0->1-Flanke. */
    if (s_stage2 && setup_edge)
        do_fetch();

    /* v6.0: gs_usb-Dispatcher (mode 7, DAUERSCHARF) an der 0->1-Flanke.
     * Ausschliessend zum one-shot-Responder (der konsumiert die Flanke). */
    if (s_gs_armed && !s_responder && setup_edge)
        gs_ep0_dispatch();

    /* v5: Responder (one-shot) an der 0->1-Flanke. */
    if (s_responder && setup_edge) {
        uint8_t r = s_responder;
        s_responder = 0u;                       /* one-shot, vor dem Senden */
        /* OEM 0x2e82c/0x2e834: Setup-Event-Bit SOFORT W1C-en, VOR dem
         * Fetch und vor jeder Antwort (Engine-Statemachine offenbar
         * gate darauf). */
        do_clear_setup();
        if (r == 1u) {
            /* Fetch (Setup lesen) + 8-Byte-IN-Antwort, Testmuster mit
             * Zaehler, damit der Host sieht, dass die Bytes frisch sind. */
            static const uint8_t pattern[8] =
                {0xC0, 0x0F, 0xFE, 0xED, 0xBA, 0xBE, 0x00, 0x01};
            do_fetch();
            do_ep0_in_tx(pattern, 8u);
            s_in_armed = 1u;         /* v5.8: auf 0x800-Flanke primen  */
        } else {
            do_ep0_stall();
        }
    }
}

/* ---- op 0x53: Status-Reply (v5.5: 80 B Payload) ---------------------------
 *  [0]      s_stage2 (Bits 0-3) | responder<<4 (Bits 4-5)
 *           | FW-Generation<<6 (Bits 6-7, v5.7: 1 = v5.7, 0 = alt)
 *  [1]      s_fetches (bisher ausgefuehrte Mailbox-14-Ops)
 *  [2..3]   s_fetch_fcnt ([SYS+0x38] beim letzten Fetch)
 *  [4..7]   s_seq (poll-Ticks; zugleich Lebtest)
 *  [8..11]  s_ev_changes
 *  [12..15] s_setup_seen (0->1-Flanken Setup-Bit)
 *  [16..17] ev_lo, [18..19] ev_hi  (frisch vom Fenster, nicht Cache)
 *  [20..21] fcnt, [22..23] mb50    (frisch vom Fenster)
 *  [24..31] FRISCH: [0x00],[0x10],[0x28],[0xe8] (v5.3-Beobachtung)
 *  [32..35] s_answers (v5.4: lief das IN-Rezept? Diagnose)
 *  [36..39] s_stalls  (v5.4: lief das Stall-Rezept? Diagnose)
 *  [40..55] 8 Halfwords [SYS+0x40] beim letzten Fetch
 *  [56..63] LETZTER Logring-Snapshot:
 *           {u16 ev_lo, u16 ev_hi, u16 seq&0xFFFF, u8 setup_edge, u8 fcnt}
 *  [64..65] ev_lo NACH letztem ReArm (v5.5; Bit 1 = 0 erwartet)
 *  [66..67] ev_hi NACH letztem ReArm
 *  [68..69] [0x08] NACH letztem ReArm (0 erwartet, Slot-Flush)
 *  [70..71] [0x18] NACH letztem ReArm (0x89 erwartet)
 *  [72..73] [0x20] NACH letztem ReArm (0x54 erwartet)
 *  [74..75] [0xb0] NACH letztem ReArm (14 erwartet)
 *  [76..77] s_rearms (u16, nur KOMPLETTE ReArms)
 *  [78]     s_rearm_step (9 = ReArm komplett durchgelaufen, v5.6)
 *  [79]     [FPGA+0x00] NACH letztem ReArm, Low-Byte (v5.6; Erwartung 0x00)
 * Modes (payload[0]): 0 = lesen, 1 = Stage 2 scharf, 2 = MANUAL-Fetch
 * jetzt, 3 = W1C-Clear Setup-Bit jetzt, 4 = RE-ARM + Responder IN
 * (naechstes Setup mit 8-Byte-Muster beantworten), 5 = RE-ARM + Responder
 * Stall, 6 = RE-ARM only (keine Antwort, nur Arm-Zustand herstellen),
 * 16..24 (0x10+N, v5.6) = RE-ARM nur bis Schritt N (Bisektion, kein
 * Responder, kein s_rearms-Increment).
 * One-shot, feuert an der 0->1-Flanke im Poll. [0] High-Nibble:
 * Responderzustand (0/1/2). [56] des NAECHSTEN Reads zeigt die Wirkung.
 * s_clears ist im [1]-Byte nicht sichtbar; die Wirkung zeigt sich am
 * Eventwort (Bit 8 = 0 danach).
 * ------------------------------------------------------------------------ */
static uint8_t s_reply[80];

const uint8_t *ep0_probe_op53(uint8_t mode) {
    uint32_t i;
    uint16_t lo, hi;
    probe_snap_t *last;

    if (mode == 1u && !s_stage2)
        s_stage2 = 1u;              /* scharf ab der NAECHSTEN 0->1-Flanke  */
    if (mode == 2u)
        do_fetch();                 /* Manual-Fetch des haengenden Setups  */
    if (mode == 3u)
        do_clear_setup();           /* Setup-Bit per W1C freimachen        */
    /* v5.8: Mode 4/5 fuehren KEINEN ReArm mehr aus! Beweislage 15:01/
     * 15:02: Der Bit-1-Handler-ReArm teardown't den Engine (Schritt 3
     * = Pass-1-Flush: Geraet stirbt ~1 s nach dem Reply; Schritt 4+ und
     * der VOLLE ReArm (v5.6, 14:34) sofort), und unsere OEM-exakte
     * Replication stellt den Bulk NICHT wieder her — der Bit-1-Handler
     * ist offenbar nur im vollen OEM-Runtime-Kontext gueltig. Der
     * v5.4-Responder dagegen lief REARM-FREI sauber (answers=1, fcnt=8,
     * Bit 0x800 latchte neu = der Engine VERLANGTE nur die IN-Prime-
     * Sequenz, s. ep0_probe_poll). Modes 6/16..24 bleiben fuer die
     * Akte verfuegbar (NIEMALS im --answer-Fluss aufrufen!). */
    if (mode == 6u || (mode >= 16u && mode <= 24u)) {
        uint8_t rlimit = (mode >= 16u && mode <= 24u)
                         ? (uint8_t)(mode - 15u) : 0u;
        do_ep0_rearm(rlimit);
    }
    if (mode == 4u)
        s_responder = 1u;           /* naechstes Setup: IN-Antwort         */
    if (mode == 5u)
        s_responder = 2u;           /* naechstes Setup: Stall              */
    if (mode == 7u)
        s_gs_armed = 1u;            /* v6.0: gs_usb-Dispatcher dauer-scharf */
    if (mode == 57u) {
        /* v6.31 m51: DEFERRED POP (py-gesteuert, NACH dem Transfer).
         * Beweislage: Der Event-Zeit-Pop wedgt (m47 Multi-Feuer,
         * m50 One-Shot — Multi-Feuer-These WIDERLEGT), aber FIFO-
         * Lesen zur 0x53-Zeit ist BEWIESEN harmlos (P2-fifo40-Dump
         * in jedem Lauf, 8 HW, auch bei dekonfigurierter Engine).
         * Mode 57 poppt JETZT min(fcnt,4) Halfwords → data-Reply und
         * liefert den FIFO-Kopf NACH dem Pop im fifo40-Dump. Zwei
         * Aufrufe beantworten die_advance_-Frage: Pop#1 erwartet das
         * Setup-Paket (0140 0004 = data 40010400), Pop#2 die OUT-
         * Daten (efbe0000), WENN [0x40]-Lesen advanct. Gleiches
         * Ergebnis = Peek (Advance woanders). 0 = FIFO leer.        */
        uint16_t fpop = rd16(SYS_FCNT);
        uint16_t hwp[4];
        uint16_t np = (uint16_t)(fpop >> 1);
        uint16_t ip;
        if (np > 4u) np = 4u;
        for (ip = 0; ip < np; ip++)
            hwp[ip] = rd16(SYS_FIFO40);
        s_gs_out_data[0] = 0u; s_gs_out_data[1] = 0u;
        s_gs_out_data[2] = 0u; s_gs_out_data[3] = 0u;
        if (np >= 1u) {
            s_gs_out_data[0] = (uint8_t)(hwp[0] & 0xFFu);
            s_gs_out_data[1] = (uint8_t)(hwp[0] >> 8);
        }
        if (np >= 2u) {
            s_gs_out_data[2] = (uint8_t)(hwp[1] & 0xFFu);
            s_gs_out_data[3] = (uint8_t)(hwp[1] >> 8);
        }
        s_gs_out_fcnt = fpop;
        if (np > 0u) {
            s_gs_out_seen = 1u;      /* POP gelaufen (spaet)          */
            s_gs_out_state = 3u;
        }
    }
    if (mode == 8u || (mode >= 9u && mode <= 15u) || mode == 26u ||
        mode == 27u || mode == 28u || mode == 29u || mode == 30u ||
        mode == 31u || mode == 32u || mode == 33u || mode == 34u ||
        mode == 35u || mode == 36u || mode == 37u || mode == 38u ||
        mode == 39u || mode == 40u || mode == 41u || mode == 42u ||
        mode == 43u || mode == 44u || mode == 45u || mode == 46u ||
        mode == 47u || mode == 48u || mode == 49u ||
        mode == 50u || mode == 51u || mode == 52u ||
        mode == 53u || mode == 54u || mode == 55u || mode == 56u ||
        mode == 58u || mode == 59u || mode == 60u ||
        mode == 61u || mode == 62u || mode == 63u) {
        /* v6.1 mode 8: passiv; mode 9-15: Bisektion (var = mode-9).
         * v6.7 LEHRE (16:32-Wedge!): Mode 16..24 = ReArm-STEPS —
         * gsout-Modes DUERFEN dort NICHT liegen! m16/m17 liefen
         * versehentlich mit rearm(1)/rearm(2) (Ergebnis kontaminiert),
         * m18 (0x12) = rearm(3) = WEDGE (Engine haengt in 0x80, s.
         * v5.5/v5.6-Lehre). NEU: var 9 = mode 26 (0x1A), var 10 =
         * mode 27 (0x1B) — ausserhalb jedes belegten Bereichs.
         * v6.8: var 11 = mode 28, var 12 = mode 29 (Bit-1-Slot-
         * Resets am Setup, mit/ohne EP-Config).
         * v6.9: var 13 = mode 30 (Bootcode-0x20-Emulation), var 14 =
         * mode 31 (zusaetzlich Op16 @ 0x20 im Teardown-Stil).
         * v6.10: var 15 = mode 32 (Bisektion Slot-Resets), var 16 =
         * mode 33 (Bisektion [0x00]-Block), var 17 = mode 34 (OEM-
         * Commit-Klasse Op0+Puls+RezeptA).
         * v6.11: var 18 = mode 35 (m27: Op0-Commit + Puls, OHNE
         * Rezept A — m26-EPIPE-These: Op 2 ist der Killer).
         * v6.12: var 19 = mode 36 (m28: Op0-Commit + Puls am Setup,
         * REZEPT A VERZOEGERT bis nach OUT-Daten im Datenpfad).
         * v6.13: var 20 = mode 37 (m29: OEM-DEFAULT-COMMIT
         * Op1@Slot1 am Setup; Datenpfad ohne Pre-Fetch, Rezept A
         * @Slot0 als Status-Prime nach W1C — Decode-Runde 18).
         * v6.14: var 21 = mode 38 (m30: BOOTCODE-SLOT-CONFIG
         * [0x08]:=0x40/[0x10]:=8/Op16 je Slot 0/1 + [0x00]:=0x80
         * am Setup-Edge, OHNE [0x28]/[0x108]/[0xb0]/[0x06]/RMW —
         * Decode-Runde 19; Datenpfad 0x4424 mit [0x34]-W1C). */
        if (mode == 8u) s_gs_out_mode = 1u;
        else {
            s_gs_out_mode = 2u;
            s_gs_out_var = (mode >= 26u) ? (uint8_t)(mode - 17u)
                                         : (uint8_t)(mode - 9u);
        }
        s_gs_armed = 1u;             /* v6.2: Arming laeuft im Dispatcher  */
    }

    lo = rd16(SYS_EV_LO);
    hi = rd16(SYS_EV_HI);
    for (i = 0; i < 80u; i++) s_reply[i] = 0u;
    s_reply[0]  = (uint8_t)(s_stage2 | (uint8_t)(s_responder << 4)
                            | (uint8_t)((EP0_PROBE_VERSION & 3u) << 6));
    s_reply[1]  = s_fetches;
    s_reply[2]  = (uint8_t)s_fetch_fcnt;       s_reply[3]  = (uint8_t)(s_fetch_fcnt >> 8);
    s_reply[4]  = (uint8_t)s_seq;               s_reply[5]  = (uint8_t)(s_seq >> 8);
    s_reply[6]  = (uint8_t)(s_seq >> 16);       s_reply[7]  = (uint8_t)(s_seq >> 24);
    s_reply[8]  = (uint8_t)s_ev_changes;        s_reply[9]  = (uint8_t)(s_ev_changes >> 8);
    s_reply[10] = (uint8_t)(s_ev_changes >> 16); s_reply[11] = (uint8_t)(s_ev_changes >> 24);
    s_reply[12] = (uint8_t)s_setup_seen;        s_reply[13] = (uint8_t)(s_setup_seen >> 8);
    s_reply[14] = (uint8_t)(s_setup_seen >> 16); s_reply[15] = (uint8_t)(s_setup_seen >> 24);
    s_reply[16] = (uint8_t)lo;                 s_reply[17] = (uint8_t)(lo >> 8);
    s_reply[18] = (uint8_t)hi;                 s_reply[19] = (uint8_t)(hi >> 8);
    s_reply[20] = (uint8_t)rd16(SYS_FCNT);     s_reply[21] = (uint8_t)(rd16(SYS_FCNT) >> 8);
    s_reply[22] = (uint8_t)rd16(SYS_STAT50);   s_reply[23] = (uint8_t)(rd16(SYS_STAT50) >> 8);
    /* v5.3: [24..39] = FRISCH gelesene Register [0x00],[0x10],[0x28],[0xe8]
     * + 4 Reservierungshalbwoerter 0 (statt der frueteren fifo00-Kopie). */
    s_reply[24] = (uint8_t)rd16(SYS_FIFO00);  s_reply[25] = (uint8_t)(rd16(SYS_FIFO00) >> 8);
    s_reply[26] = (uint8_t)rd16(SYS_CTRL10);  s_reply[27] = (uint8_t)(rd16(SYS_CTRL10) >> 8);
    s_reply[28] = (uint8_t)rd16(SYS_STAT28);  s_reply[29] = (uint8_t)(rd16(SYS_STAT28) >> 8);
    s_reply[30] = (uint8_t)rd16(SYS_DATAE8);  s_reply[31] = (uint8_t)(rd16(SYS_DATAE8) >> 8);
    if (s_gs_armed && s_gs_out_var >= 21u) {
        /* v6.14 m30: [24..31] = Config-Readback vom ARM-Zeitpunkt.
         * v6.16 m32 (var 23): [24..25] = [0x28]-Readback (Modus-
         * Beweis: 0xBD21 = Clear gehalten + Statusbits, 0xBDA1 =
         * Clear zurueckgesetzt), Rest wie m30.                     */
        if (s_gs_out_var >= 30u) {
            /* v6.21 m39: [24..25]=[0x18]-RB (Soll 0x89), [26..27]=
             * [0x2c]-RB (Soll 0), [28..29]=[0x20]-RB (Soll 0x54),
             * [30..31]=[0x28]-RB (Soll 0x0DA1|Statusbits).        */
            s_reply[24] = (uint8_t)s_m38_reg18;  s_reply[25] = (uint8_t)(s_m38_reg18 >> 8);
            s_reply[26] = (uint8_t)s_m38_reg2c;  s_reply[27] = (uint8_t)(s_m38_reg2c >> 8);
            s_reply[28] = (uint8_t)s_m39_reg20;  s_reply[29] = (uint8_t)(s_m39_reg20 >> 8);
            s_reply[30] = (uint8_t)s_m39_reg28;  s_reply[31] = (uint8_t)(s_m39_reg28 >> 8);
        } else if (s_gs_out_var >= 29u) {
            /* v6.20 m38: [24..25]=[0x18]-RB (Soll 9), [26..27]=
             * [0x2c]-RB (Soll 0), [28..29]=ID [0xe0], [30..31]=
             * ID [0xe4] (Gate: (hi<<16|lo)>>8 == 0x1581).       */
            s_reply[24] = (uint8_t)s_m38_reg18;  s_reply[25] = (uint8_t)(s_m38_reg18 >> 8);
            s_reply[26] = (uint8_t)s_m38_reg2c;  s_reply[27] = (uint8_t)(s_m38_reg2c >> 8);
            s_reply[28] = (uint8_t)s_m38_id_e0;   s_reply[29] = (uint8_t)(s_m38_id_e0 >> 8);
            s_reply[30] = (uint8_t)s_m38_id_e4;   s_reply[31] = (uint8_t)(s_m38_id_e4 >> 8);
        } else if (s_gs_out_var >= 26u) {
            /* v6.19 m35: [24..27] = Bootcode-ctx-Pointer *(0xa310),
             * [28..31] = Readback des beschriebenen Felds [ctx+0x60]
             * (Soll == wlen des Host-Requests — Beweis, dass der
             * ctx-RAM-Write griff und der Pointer valide ist).     */
            s_reply[24] = (uint8_t)s_m35_ctx;
            s_reply[25] = (uint8_t)(s_m35_ctx >> 8);
            s_reply[26] = (uint8_t)(s_m35_ctx >> 16);
            s_reply[27] = (uint8_t)(s_m35_ctx >> 24);
            s_reply[28] = (uint8_t)s_m35_rb;
            s_reply[29] = (uint8_t)(s_m35_rb >> 8);
            s_reply[30] = (uint8_t)(s_m35_rb >> 16);
            s_reply[31] = (uint8_t)(s_m35_rb >> 24);
        } else if (s_gs_out_var >= 24u) {
            s_reply[24] = (uint8_t)s_gs_cfg20;     s_reply[25] = (uint8_t)(s_gs_cfg20 >> 8);
            s_reply[26] = (uint8_t)s_gs_cfg28;     s_reply[27] = (uint8_t)(s_gs_cfg28 >> 8);
            s_reply[28] = (uint8_t)s_gs_cfg08_s0;  s_reply[29] = (uint8_t)(s_gs_cfg08_s0 >> 8);
            s_reply[30] = (uint8_t)s_gs_cfg10_s0;  s_reply[31] = (uint8_t)(s_gs_cfg10_s0 >> 8);
        } else if (s_gs_out_var >= 23u) {
            s_reply[24] = (uint8_t)s_gs_cfg28;     s_reply[25] = (uint8_t)(s_gs_cfg28 >> 8);
            s_reply[26] = (uint8_t)s_gs_cfg08_s0;  s_reply[27] = (uint8_t)(s_gs_cfg08_s0 >> 8);
            s_reply[28] = (uint8_t)s_gs_cfg10_s0;  s_reply[29] = (uint8_t)(s_gs_cfg10_s0 >> 8);
            s_reply[30] = (uint8_t)s_gs_cfg08_s1;  s_reply[31] = (uint8_t)(s_gs_cfg08_s1 >> 8);
        } else {
            s_reply[24] = (uint8_t)s_gs_cfg08_s0;  s_reply[25] = (uint8_t)(s_gs_cfg08_s0 >> 8);
            s_reply[26] = (uint8_t)s_gs_cfg10_s0;  s_reply[27] = (uint8_t)(s_gs_cfg10_s0 >> 8);
            s_reply[28] = (uint8_t)s_gs_cfg08_s1;  s_reply[29] = (uint8_t)(s_gs_cfg08_s1 >> 8);
            s_reply[30] = (uint8_t)s_gs_cfg10_s1;  s_reply[31] = (uint8_t)(s_gs_cfg10_s1 >> 8);
        }
    }
    /* v5.4: [32..39] = answers/stalls-Zaehler (Rezept-Ausfuehrung beweisen) */
    s_reply[32] = (uint8_t)s_answers;         s_reply[33] = (uint8_t)(s_answers >> 8);
    s_reply[34] = (uint8_t)(s_answers >> 16); s_reply[35] = (uint8_t)(s_answers >> 24);
    s_reply[36] = (uint8_t)s_stalls;          s_reply[37] = (uint8_t)(s_stalls >> 8);
    s_reply[38] = (uint8_t)(s_stalls >> 16);  s_reply[39] = (uint8_t)(s_stalls >> 24);
    for (i = 0; i < 8u; i++) {
        s_reply[40 + i * 2u] = (uint8_t)s_fetch_fifo40[i];
        s_reply[41 + i * 2u] = (uint8_t)(s_fetch_fifo40[i] >> 8);
    }
    last = &s_snap[(uint8_t)((s_head + SNAP_N - 1u) % SNAP_N)];
    if (s_ev_changes != 0u) {
        s_reply[56] = (uint8_t)last->ev_lo;  s_reply[57] = (uint8_t)(last->ev_lo >> 8);
        s_reply[58] = (uint8_t)last->ev_hi;  s_reply[59] = (uint8_t)(last->ev_hi >> 8);
        s_reply[60] = (uint8_t)last->seq;    s_reply[61] = (uint8_t)(last->seq >> 8);
        s_reply[62] = (uint8_t)last->setup_edge;
        s_reply[63] = (uint8_t)last->fcnt;
    }
    if (s_gs_armed) {         /* v6.2: OUT-Data-Stage-Diagnose
                                 * ueberschreibt den Event-Snap [56..63]:
                                 * [56] out_armed  [57] out_seen
                                 * [58..61] erste 4 empfangene Bytes     */
        s_reply[56] = s_gs_out_armed;
        s_reply[57] = s_gs_out_seen;
        s_reply[58] = s_gs_out_data[0];  s_reply[59] = s_gs_out_data[1];
        s_reply[60] = s_gs_out_data[2];  s_reply[61] = s_gs_out_data[3];
        s_reply[62] = s_gs_out_var;      /* v6.3: 0=voll 1=ohne Op2 2=nur Op2 */
        s_reply[63] = (uint8_t)s_gs_out_fcnt;   /* v6.8: fcnt des OUT-Fetch */
    }
    /* v5.5: [64..79] Post-ReArm-Diagnose — v6.0: bei gs-Armierung (mode 7)
     * UMNUTZT als Dispatcher-Diagnose (ReArm ist bewusst abgeschaltet,
     * s_post_rearm bleibt 0). Mapping (py spiegelt es):
     *   [64..65] dispatched  [66..67] zlp  [68..69] unknown
     *   [70] last_bm [71] last_breq [72..73] last_wlen [74] last_action
     *   [75] = EP0_PROBE_VERSION (voll) [76..77] = 7 (gs-Marker)
     *   [78] armed  [79] out_state (v6.1: 1=OUT wartet)              */
    s_reply[64] = (uint8_t)s_gs_dispatched; s_reply[65] = (uint8_t)(s_gs_dispatched >> 8);
    s_reply[66] = (uint8_t)s_gs_zlp;        s_reply[67] = (uint8_t)(s_gs_zlp >> 8);
    s_reply[68] = (uint8_t)s_gs_unknown;     s_reply[69] = (uint8_t)(s_gs_unknown >> 8);
    s_reply[70] = s_gs_last_bm;
    s_reply[71] = s_gs_last_breq;
    s_reply[72] = (uint8_t)s_gs_last_wlen;  s_reply[73] = (uint8_t)(s_gs_last_wlen >> 8);
    s_reply[74] = s_gs_last_action;
    s_reply[75] = (uint8_t)EP0_PROBE_VERSION;  /* v6.0: volle FW-Generation (2-Bit-Feld [0] laeuft bei Version 4 ueber) */
    s_reply[76] = 7u;                        s_reply[77] = 0u;
    s_reply[78] = s_gs_armed;
    s_reply[79] = s_gs_out_state;  /* v6.2: 0=nix 1=pend 2=armed 3=Daten */
    return s_reply;
}

#endif /* CANCASE_EP0_PROBE */
