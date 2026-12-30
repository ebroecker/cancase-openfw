#!/usr/bin/env python3
"""xlcan_oracle.py — oracle stick as the counterpart for xlcan tests.

BASED ON THE PROVEN APPROACH (E2E-GREEN 2026-12-19, e2e_pycan3.py /
phase_next stick_preflight): raw pyserial @ 1000000 baud + VALIDATED
C/S6/O/F preflight with max. 2 cycles (S6-BEL first-access quirk: cycle 1
may acknowledge with BEL, cycle 2 OK). python-cans slcan init is FORBIDDEN
on this stick (does not open it reliably).

Role selection:
  --send N [@interval]    Send N frames (for DUT receive tests: the
                          monitor/D3/candump on the DUT side must see them).
                          Payload = seq byte + 0xA5 filler.
  --listen SEC            Listen for SEC seconds and decode frames
                          (for DUT transmit tests D4/D0 --tx).
  --expect LINE           Exactly ONE expected slcan line (without CR,
                          e.g. 't1234DEADBEEF') in the --listen window,
                          background=0 -> VERDICT GREEN/RED.
  --echo                  Send every received frame back with ID+0x100 and
                          seq+1 (continuous loop mode, good for
                          --monitor).
  Combinations work: '--send 10 --listen 5', '--echo --listen 30'.

Discipline (project record): ONE attempt per invocation, fail-closed, no
replug shenanigans during a running test, bitrate ONLY via the preflight S
command (no 0x25 to the FW — the DUT side does that; 0x22 is reserved).

Invocation:
  sudo python3 xlcan_oracle.py --send 10                # 10 frames 0x7A1
  sudo python3 xlcan_oracle.py --listen 10             # listen/decode
  sudo python3 xlcan_oracle.py --listen 5 --expect 't1234DEADBEEF'   # D4
  sudo python3 xlcan_oracle.py --listen 30 --echo      # continuous dialogue
  sudo python3 xlcan_oracle.py --send 100 --scode S8    # 1 Mbit instead of 500k
"""
import sys
import time
import argparse

try:
    import serial
except ImportError:
    print("FEHLER: pyserial fehlt: sudo apt install python3-serial")
    sys.exit(1)

# slcan S codes (standard assignment; S6 = 500k is the proven E2E setting)
S_CODES = {
    "S0": 100000, "S1": 125000, "S2": 50000, "S3": 25000,
    "S4": 10000, "S5": 5000, "S6": 500000, "S7": 800000, "S8": 1000000,
}


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def stick_preflight(sl, scode, tries=4):
    """Validated C/<S>/O/F cycle (proven logic, fail-closed).
    The S6-BEL first-access quirk is FLAKY (observed 2026-12-22:
    BEL even in cycle 2) — therefore: a BEL/empty response to the S code
    is retryable in EVERY cycle, max. <tries> cycles, 1 s settling
    pause between cycles. The preflight passes only once a complete cycle
    is clean."""
    scmd = ("%s\r" % scode).encode()
    for attempt in range(tries):
        ok_cycle = True
        for cmd, desc in [(b"C\r", "C"), (scmd, scode),
                          (b"O\r", "O"), (b"F\r", "F")]:
            sl.write(cmd)
            time.sleep(0.6)
            resp = sl.read(256)
            log("Stick %s (Zyklus %d/%d): %r"
                % (desc, attempt + 1, tries, resp))
            if desc == "F":
                if not resp.startswith(b"F"):
                    ok_cycle = False
            elif b"\r" not in resp:
                ok_cycle = False
                if desc == scode:
                    log("%s BEL/leer (bekannter Erstzugriffs-Quirk, "
                        "flaky) — wiederhole Zyklus" % scode)
        if ok_cycle:
            log("Stick-Preflight GRUEN (C, %s, O, F alle OK)" % scode)
            return True
        time.sleep(1.0)		# Let the stick settle
    log("Stick-Preflight ROT nach %d Zyklen — fail-closed, KEIN Test."
        % tries)
    return False


def fmt_line(frame_id, data, ext=False, rtr=False):
    """slcan line WITHOUT CR (E2E reference style: 't3218DEADBEEF...')."""
    if ext:
        line = ("R" if rtr else "T") + ("%08X" % frame_id)
    else:
        line = ("r" if rtr else "t") + ("%03X" % frame_id)
    line += "%X" % len(data)
    if not rtr:
        line += data.hex().upper()
    return line


def parse_line(part):
    """Decode an incoming slcan line: (id, data, ext, rtr) or None."""
    if not part or part[0:1] not in b"tTrR":
        return None
    ext = part[0:1] in b"TR"
    rtr = part[0:1] in b"rR"
    nid = 8 if ext else 3
    try:
        fid = int(part[1:1 + nid], 16)
        dlc = int(part[1 + nid:2 + nid], 16)
        data = bytes.fromhex(part[2 + nid:2 + nid + 2 * dlc].decode("ascii"))
    except (ValueError, UnicodeDecodeError):
        return None
    if rtr:
        data = b""
    return fid, data, ext, rtr


def send_frames(sl, n, frame_id, interval):
    for seq in range(n):
        data = bytes([seq & 0xFF]) + b"\xA5" * 7
        line = fmt_line(frame_id, data)
        sl.write(line.encode() + b"\r")
        log("TX %03d: %s (Seq %02d)" % (seq + 1, line, seq))
        time.sleep(interval)
    log("Senden fertig: %d Frames auf 0x%03X, Intervall %.3f s"
        % (n, frame_id, interval))


def listen(sl, seconds, expect=None, echo=False, echo_off=0x100):
    """Listen, decode, optionally check the expected line and/or
    echo. Returns (hits, bg, rx_count)."""
    hits = 0
    rx_count = 0
    bg = []
    exp_line = expect.encode() if expect else None
    sl.reset_input_buffer()
    end = time.monotonic() + seconds
    log("Listen %0.1f s%s%s" % (seconds,
                                ", erwarte 1x %r" % expect if expect else "",
                                ", Echo an (ID+0x%X)" % echo_off if echo else ""))
    while time.monotonic() < end:
        buf = sl.read(4096)
        if not buf:
            time.sleep(0.01)
            continue
        for part in buf.split(b"\r"):
            if not part:
                continue
            if exp_line is not None and part == exp_line:
                hits += 1
                log("EXPECT-TREFFER: %s" % part.decode("ascii",
                                                       "replace"))
                continue
            dec = parse_line(part)
            if dec is None:
                bg.append(part)
                log("  NICHT-SLCAN (Hintergrund): %r" % part[:40])
                continue
            rx_count += 1
            fid, data, ext, rtr = dec
            log("  RX: id=0x%X ext=%d rtr=%d dlc=%d data=%s" %
                (fid, ext, rtr, len(data), data.hex().upper()))
            if exp_line is not None:
                bg.append(part)
            if echo:
                rid = (fid + echo_off) & (0x1FFFFFFF if ext else 0x7FF)
                rdata = bytes([(data[0] + 1) & 0xFF]) + data[1:] if data \
                    else data
                rline = fmt_line(rid, rdata, ext, rtr)
                sl.write(rline.encode() + b"\r")
                log("  ECHO: %s" % rline)
    return hits, bg, rx_count


def main():
    ap = argparse.ArgumentParser(
        description="Orakel-Stick als Gegenspieler (raw slcan, bewaehrt)")
    ap.add_argument("--port", default="/dev/ttyUSB0",
                    help="Serial-Port des Sticks (default /dev/ttyUSB0)")
    ap.add_argument("--baud", type=int, default=1000000,
                    help="Serial-Baudrate (default 1000000, bewaehrt)")
    ap.add_argument("--scode", default="S6", choices=sorted(S_CODES),
                    help="slcan-Bitrate-Code (default S6 = 500k; "
                         "DUT-Seite muss dieselbe Bitrate haben)")
    ap.add_argument("--send", type=int, default=0, metavar="N",
                    help="N Frames senden (Seq-Byte + 0xA5)")
    ap.add_argument("--send-id", type=lambda x: int(x, 0), default=0x7A1,
                    help="Frame-ID beim Senden (default 0x7A1)")
    ap.add_argument("--interval", type=float, default=0.1,
                    help="Sende-Intervall in s (default 0.1)")
    ap.add_argument("--listen", type=float, default=0.0, metavar="SEK",
                    help="SEK Sekunden hoeren/dekodieren")
    ap.add_argument("--expect", metavar="ZEILE",
                    help="genau 1x erwartete slcan-Zeile im Listen-Fenster "
                         "(ohne CR), z. B. 't1234DEADBEEF'")
    ap.add_argument("--echo", action="store_true",
                    help="jeden Frame mit ID+0x100, Seq+1 zurueckschicken")
    ap.add_argument("--preflight-tries", type=int, default=4,
                    help="max. Preflight-Zyklen gegen den flaky S6-BEL-Quirk (Default 4)")
    ap.add_argument("--echo-offset", type=lambda x: int(x, 0),
                    default=0x100, help="Echo-ID-Offset (default 0x100)")
    args = ap.parse_args()

    if not (args.send or args.listen or args.expect):
        ap.error("Nichts zu tun: --send, --listen oder --expect angeben")
    if args.expect and not args.listen:
        args.listen = 5.0          # Default expectation window 5 s
        log("--expect ohne --listen: nutze Standardfenster 5 s")

    log("=== Orakel %s @%d Baud, Bitrate %s (%d bit/s) ===" %
        (args.port, args.baud, args.scode, S_CODES[args.scode]))
    try:
        sl = serial.Serial(args.port, args.baud, timeout=0.5)
    except serial.SerialException as e:
        log("FEHLER: Port nicht oeffnbar: %s" % e)
        return 2

    if not stick_preflight(sl, args.scode, args.preflight_tries):
        sl.close()
        return 1
    sl.reset_input_buffer()

    # Optionally send first, then listen (in the same run)
    if args.send:
        send_frames(sl, args.send, args.send_id, args.interval)

    hits = None
    bg = []
    rx = 0
    if args.listen:
        hits, bg, rx = listen(sl, args.listen, args.expect,
                              args.echo, args.echo_offset)

    # Shutdown: deliberately leave the stick in O state (proven practice)
    sl.close()
    log("Stick-Serial geschlossen (Stick bleibt in O-Stellung)")

    if args.expect is not None:
        ok = hits == 1 and not bg
        print("ORAKEL-URTEIL: %s (Treffer=%d, erwartet 1; Hintergrund=%d)"
              % ("GRUEN" if ok else "ROT", hits, len(bg)))
        return 0 if ok else 1
    if args.listen:
        print("ORAKEL: %d Frame(s) gehoert" % rx)
    log("=== Orakel Ende ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
