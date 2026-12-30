#!/usr/bin/env python3
"""Idle flood test without a driver: USB pause first, then check for signs of life."""

import argparse
import struct
import sys
import time

import xlcan_probe as probe


def safe_send(dev, op, payload=b"", **kwargs):
    """Report USB errors as diagnostic results instead of tracebacks."""
    try:
        return probe.send_op(dev, op, payload, **kwargs)
    except probe.usb.core.USBError as e:
        probe.log("USB FEHLER op=0x%02X (rc=%s)" % (op, probe._usb_rc(e)))
        return None


def read_ident(dev):
    return probe.reply_ident(safe_send(dev, 0x33))


def dump_records(r):
    """Print records as in the probe; False for an invalid layout."""
    n = r[8]
    if len(r) != probe.v020.REPLY_HDR_LEN + 20 * n:
        probe.log("RX: ungueltige Record-Laenge got=%d n=%d" % (len(r), n))
        return False
    for k in range(n):
        rec = r[9 + 20 * k:9 + 20 * (k + 1)]
        ltick, ch, ext, rtr, dlc, cid = struct.unpack_from("<IBBBBI", rec, 0)
        if dlc > 8:
            probe.log("RX: ungueltiger DLC %u" % dlc)
            return False
        data = rec[12:12 + dlc]
        probe.log("  RX: tick=%d ch=%d id=0x%X ext=%d rtr=%d dlc=%d "
                  "data=%s" % (ltick, ch, cid, ext, rtr, dlc,
                               data.hex().upper()))
    return True


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Orakel-Flut waehrend eines USB-freien Idle-Fensters")
    ap.add_argument("--idle", type=float, default=15.0, metavar="SEK",
                    help="Sekunden ohne jeglichen USB-Traffic (default 15)")
    args = ap.parse_args(argv)
    if args.idle < 0:
        ap.error("--idle muss >= 0 sein")

    dev = None
    try:
        dev = probe.attach()
        ident = read_ident(dev)
        if ident != probe.EXPECTED_IDENT:
            probe.log("GATE: Ident %r, erwartet %r" %
                      (ident, probe.EXPECTED_IDENT))
            return 3
        probe.log("Ident: " + ident)

        r = safe_send(dev, 0x25, struct.pack("<IIB", 500000, 1, 0))
        if r is None or len(r) < 17 or r[16] != 0:
            probe.log("op 0x25 bitrate=500000 listen=1: FEHLER")
            return 3
        probe.log("op 0x25 bitrate=500000 listen=1: GRUEN")

        probe.log("IDLE: %.3f s GAR KEIN USB-Traffic — jetzt Orakel starten" %
                  args.idle)
        sys.stdout.flush()
        time.sleep(args.idle)  # deliberately no read, write, or EP drain
        probe.log("IDLE: Fenster vorbei, 0x46 mit 500-ms-Budget")

        r = safe_send(dev, 0x46, b"\0", read_timeout_ms=500,
                      reply_budget_s=0.5)
        flood_ok = r is not None and len(r) >= 16 + 42
        if flood_ok:
            p = r[16:]
            rxc = struct.unpack_from("<I", p, 8)[0]
            probe.log("NACH FLUT: 0x46 ok (rx=%d fw_state=%d)" %
                      (rxc, p[24]))
        else:
            probe.log("NACH FLUT: 0x46 STUMM")

        rx_ok = True
        for i in range(3):
            r = safe_send(dev, 0x21, read_timeout_ms=30)
            if r is None or len(r) < probe.v020.REPLY_HDR_LEN:
                rx_ok = False
                probe.log("0x21 Poll %d: keine Antwort" % i)
            elif r[8] == 0:
                probe.log("0x21 Poll %d: idle (gueltiger n=0-Reply)" % i)
            elif not dump_records(r):
                rx_ok = False
            else:
                probe.ack_rx(dev, r)

        if not probe._v020_finish_rx(dev):
            rx_ok = False
        final_ident = read_ident(dev)
        ident_ok = final_ident == probe.EXPECTED_IDENT
        probe.log("ABSCHLUSS: Ident %s" % (final_ident or "<keine Antwort>"))
        ok = flood_ok and rx_ok and ident_ok
        print("URTEIL: " + ("GRUEN" if ok else "ROT"))
        return 0 if ok else 3
    finally:
        if dev is not None:
            probe.usb.util.dispose_resources(dev)


if __name__ == "__main__":
    sys.exit(main())
