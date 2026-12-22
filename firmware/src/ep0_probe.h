/* cancase-openfw, G0'-Liveprobe v2: EP0-Setup-Event-Empfang unter openfw.
 *
 * Beweisgrundlage (EP0_BEFUND.md, fw.dis OEM 8.7.16): Der FPGA-Engine meldet
 * EP0-Setup an die RAM-FW: Eventwort = [FPGA+0x30] | [FPGA+0x34]<<16,
 * Setup-Event = Bit 0x100; Empfang: Mailbox [FPGA+0x58]:=14, Bytecount
 * [FPGA+0x38]==8, 8 Bytes aus 16-Bit-FIFO. Event-Bits werden per W1C
 * geloescht (OEM-Helper 0x30aec: Bitwert an [FPGA+0x30] zurueckschreiben).
 *
 * Erstlauf-Befund (2026-12-19): Bit 0x100 latched seit Boot (0x3106
 * statisch), weil openfw das Setup-Event nie konsumiert — neue Setups
 * sind nicht als Flanke sichtbar, solange das alte haengt. Deshalb v2:
 *
 * DISZIPLIN:
 *   Stage 1 (Default): NUR LESEN (Eventwort-Sampling).
 *   mode 1 (Op 0x53): Stage 2 scharf = Mailbox-14-Fetch je 0->1-Flanke.
 *   mode 2 (Op 0x53): MANUAL-Fetch JETZT (liest das haengende Setup samt
 *     Bytes; einziges Write: OEM-Mailbox-Op 14).
 *   mode 3 (Op 0x53): W1C-Clear des Setup-Bits JETZT (OEM-0x30aec-
 *     Semantik; einziges Write: 0x0100 an [FPGA+0x30]). Danach kann ein
 *     NEUER Setup als frische 0->1-Flanke sichtbar werden.
 *
 * Default-Build (ohne -DCANCASE_EP0_PROBE): die Datei ist dank
 * GESAMT-GUARD eine LEERE Uebersetzungseinheit — der Default-Build
 * bleibt bit-identisch (Hash-Gate 2c337962...).
 */
#ifndef CANCASE_EP0_PROBE_H
#define CANCASE_EP0_PROBE_H

#include <stdint.h>

/* Einmal pro Main-Loop-Pass rufen (Anfang slc_poll). Billig: 2 Halfword-
 * Reads + Vergleich; nur bei Aenderung des kombinierten Eventworts wird
 * ein Snapshot geschrieben. */
void ep0_probe_poll(void);

/* op 0x53 (NUR Probe-Build): payload[0] = mode
 *   0 = nur Status lesen (80-B-Reply, Layout siehe ep0_probe.c)
 *   1 = Stage 2 scharf schalten (Fetch bei naechster Setup-Flanke)
 *   2 = MANUAL-Fetch jetzt (haengendes Setup + Bytes lesen)
 *   3 = W1C-Clear Setup-Bit jetzt (Bit 8 freimachen)
 *   4 = Responder IN (v5.8: KEIN ReArm mehr!): naechstes Setup mit
 *       8-Byte-Muster beantworten. Rezept wie v5.4 (0x2db74: 14,
 *       [0x58]:=1, [0x38]:=8, 4 Halbwoerter in [FPGA+0x40], ein Strobe
 *       nach allen Daten, [0x50]:=4; vorher Setup-Bit W1C-en wie OEM
 *       0x2e834). NEU v5.8: Nach dem Rezept auf die 0x800-Flanke
 *       (IN-Token, v5.4-Beweis) die OEM-Prime-Sequenz 0x2f2b0:
 *       [0x30]:=0x800+S, [0x34]:=0+S, [0x58]:=14+S, [0x58]:=0+S,
 *       [0x50]:=2+S (Commit 2 liefert die IN-Daten ans Data-Stage).
 *   5 = Responder Stall (v5.8: KEIN ReArm mehr): naechstes Setup
 *       stallen (0x2db08-Rezept: 14, [0x58]:=1, [FPGA+0x50]:=1, je
 *       mit Strobe)
 *   6 = RE-ARM only (NUR fuer die Akte/Diagnose — der ReArm teardown't
 *       den Engine nachweislich, s. v5.8-Blockkommentar in ep0_probe.c;
 *       im --answer-Fluss NIEMALS aufrufen)
 *   16..24 (0x10+N, v5.6) = RE-ARM nur bis Schritt N (Bisektion)
 *   8 = mode 8 (v6.1): wie 7, aber Vendor-OUT PASSIV (kein Commit)
 *       — OUT-Data-Stage-Experiment (live: NAK/Timeout 110, kein EPIPE).
 *   9 = mode 9 (v6.2 BOOTCODE-ARMING): wie 7, aber Vendor-OUT armierter
 *       die OUT-Data-Stage NACH BOOTCODE-REZEPT (Bootcode-Disas, der
 *       Bootcode ist der LIVE USB-Stack): [0x58]:=14, W1C 1 an [0x30],
 *       [0x50]:=2 (Vendor-breq-1-Pfad file 0x4338-0x4384). Der Poll
 *       liest bei Event-Bit 0x20 die Daten aus FIFO [0x40] (halbwort-
 *       weise, Bootcode-Reader 0x5954), W1C 0x20, Fetch-14-Re-Arm und
 *       quittiert die Status-Stage mit ZLP IN. KEIN RAM-Zugriff!
 *   7 = gs_usb-EP0-DISPATCHER DAUER-SCHARF (v6.0, NICHT one-shot):
 *       JEDES Setup wird anhand des Fetch-Inhalts (fifo40) dispatcht.
 *       Vendor-IN: breq 4 BT_CONST (40 B, MODERN feature-first),
 *       5 DEVICE_CONFIG (8 B), 6 TIMESTAMP (4 B), 7 IDENTIFY (4 B),
 *       14 GET_STATE (12 B), 16 GET_FILTER (4 B), je min(wLen),
 *       via do_ep0_in_tx + IN-Prime (bewiesene 0x2db74/0x2f2b0-Kette).
 *       Vendor-OUT (0/1/2/3/15): ZLP-Status-Quittung (OUT-Daten-Decode
 *       v6.1). Alles andere: NAK (kein Touch der Engine). Gilt nur,
 *       wenn Responder 0 (Modes nicht mischen).
 * Modes 4/5 one-shot an der 0->1-Flanke im Poll; mode 7 dauerhaft.
 * Reply-Byte [0]: Bits 0-3 stage2, Bits 4-5 responder (0/1/2),
 * Bits 6-7 FW-Generation & 3 (0 = v5.5/6, 1 = v5.7, 2 = v5.8,
 * 3 = v5.9, 4 = v6.0, 5 = v6.1, 6 = v6.2) — steht VOLL in Reply[75], da das
 * 2-Bit-Feld ab Version 4 ueberlaeuft.
 * Rueckgabe: Zeiger auf statische 80-Byte-Payload (gueltig bis zum
 * naechsten Aufruf). [64..79] = bei mode 7 gs-Diagnose: [64..65]
 * dispatched, [66..67] zlp, [68..69] unknown, [70] last_bm,
 * [71] last_breq, [72..73] last_wlen, [74] last_action (1=IN-Data,
 * 2=ZLP, 3=unbekannt), [75] EP0_PROBE_VERSION, [76..77] = 7 (Marker),
 * [78] armed, [79] out_state (v6.2: 0=nix 1=pend 2=armed 3=Daten
 * gesehen); [56..63] im gs-Modus = OUT-Data-Stage-Diagnose
 * (v6.2): [56] out_armed, [57] out_seen, [58..61] erste 4
 * empfangene Datenbytes; sonst Post-ReArm-Diagnose: ev_lo/ev_hi/
 * [0x08]/[0x18]/[0x20]/[0xb0] nach dem letzten ReArm (u16 je),
 * rearms-Zaehler (u16, nur komplette), rearm_step (9 = komplett,
 * v5.6 mit OEM-0x2b5f0-Abschluss: [0x06]:=15 + [0x00]-Fixup mit
 * 0x400-Trigger — ohne ihn blieb der Engine in [0x00]=0x80 haengen,
 * der 14:24-Wedge), [79] = [0x00] nach ReArm (Low-Byte, Erwartung 0). */
const uint8_t *ep0_probe_op53(uint8_t mode);

#endif /* CANCASE_EP0_PROBE_H */
