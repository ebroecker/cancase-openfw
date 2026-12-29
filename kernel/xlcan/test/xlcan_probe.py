#!/usr/bin/env python3
"""xlcan_probe.py — D0: Userspace-Protokollcheck gegen openfw FW v0.21.

PFLICHT-GATE vor dem Treiber: Laesst das Wire-Protokoll (ops 0x33/0x25/
0x23/0x24/0x21/0x46, optional 0x48 TX-Trace) sauber antworten, OHNE
Kernelbeteiligung. Nutzt die ueber 60 Laeufe bewaehrte Transportlogik aus
ep0_probe.py (0x90-Marker-
Scan, Chunk-Akkumulation, Drain). OP 0x21 nutzt ab v0.20 stattdessen den
eigenen 9-B-Peek+ACK-Header aus lib/python/v020_peek_ack.py.
KEIN set_configuration, KEIN op 0x66.

Nutzung:
    sudo python3 xlcan_probe.py                       # Ident + Diag
    sudo python3 xlcan_probe.py --bitrate 500000
    sudo python3 xlcan_probe.py --clear-counters --channel 0
    sudo python3 xlcan_probe.py --bitrate 500000 --tx 't1234DEADBEEF' --rx 10
    sudo python3 xlcan_probe.py --listen-only --bitrate 500000

--tx nur mit haengendem Orakel-Setup schicken (Projekt-Disziplin)!
"""
import sys
import time
import argparse
import atexit
import struct
from pathlib import Path

# Produktions-Peek+ACK-Pump gemeinsam mit den Offline-/Soak-Tests nutzen.
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "lib" / "python"))
import v020_peek_ack as v020

try:
    import usb.core
    import usb.util
except ImportError:
    print("FEHLER: pyusb fehlt: sudo apt install python3-usb")
    sys.exit(1)

VID, PID = 0x1248, 0x1001
EP_OUT, EP_IN = 0x01, 0x81
CFG_REQUIRED = 2
EXPECTED_IDENT = "openfw cancase-openfw v0.21"
REPLY_CAP = 512
DRAIN_MAX_READS = 8
IO_TIMEOUT_MS = 200
REPLY_BUDGET_S = 2.0


def log(msg):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), msg))


def _rawdump_flush(dev):
    """Anzahl aufeinanderfolgender identischer Dumps nachziehen."""
    repeats = getattr(dev, "_xlcan_rawdump_repeats", 0)
    if not repeats:
        return
    op, got, hexdata = dev._xlcan_rawdump_last
    log("RAWDUMP op=0x%02X got=%d: %s (+%d identische Wiederholungen)" %
        (op, got, hexdata, repeats))
    dev._xlcan_rawdump_repeats = 0


def _rawdump(dev, op, buf):
    """Erste 32 Bytes ausgeben, nur identische Folgen zusammenfassen."""
    got = len(buf)
    hexdata = buf[:32].hex()
    key = (op, got, hexdata)
    if getattr(dev, "_xlcan_rawdump_last", None) == key:
        dev._xlcan_rawdump_repeats += 1
        return
    _rawdump_flush(dev)
    log("RAWDUMP op=0x%02X got=%d: %s" % (op, got, hexdata))
    dev._xlcan_rawdump_last = key
    dev._xlcan_rawdump_repeats = 0


def reply_ident(reply):
    """Ident aus einem vollstaendigen 0x33-Reply dekodieren."""
    if reply is None or len(reply) < 16:
        return None
    length = struct.unpack_from("<I", reply, 12)[0]
    if length > len(reply) - 16:
        return None
    return reply[16:16 + length].decode("ascii", "replace")


def attach():
    dev = usb.core.find(idVendor=VID, idProduct=PID)
    if dev is None:
        log("FEHLER: kein CANcase XL (VID 0x%04X PID 0x%04X)" % (VID, PID))
        sys.exit(1)
    cfg = dev.get_active_configuration()
    if cfg is None or cfg.bConfigurationValue != CFG_REQUIRED:
        bcv = -1 if cfg is None else cfg.bConfigurationValue
        log("GATE: aktive Config %d != %d — nicht unsere FW "
            "(Bootcode? fwloader starten). KEIN set_configuration." %
            (bcv, CFG_REQUIRED))
        sys.exit(2)
    iface = cfg.interfaces()[0]
    if dev.is_kernel_driver_active(iface.bInterfaceNumber):
        log("Hinweis: Kernel-Treiber aktiv auf Interface 0 "
            "(xlcan?) — detach.")
        dev.detach_kernel_driver(iface.bInterfaceNumber)
    usb.util.claim_interface(dev, iface)
    # Drain: EP leeren (bewaehrte Praxis, 5x512)
    for _ in range(5):
        try:
            dev.read(EP_IN, 512, IO_TIMEOUT_MS)
        except usb.core.USBError:
            pass
    log("Attach OK: config=2, EP geleert (kein set_configuration)")
    atexit.register(_rawdump_flush, dev)
    return dev


def _is_timeout(error):
    text = str(error).lower()
    return "timed out" in text or "timeout" in text


def _is_overflow(error):
    text = str(error).lower()
    return (getattr(error, "errno", None) == 75 or
            getattr(error, "backend_error_code", None) == 75 or
            "overflow" in text or "errno 75" in text)


def _drain_in(dev):
    """EP_IN begrenzt mit 512-B-Reads leeren; True nur bei sauberem Timeout."""
    for _ in range(DRAIN_MAX_READS):
        try:
            dev.read(EP_IN, REPLY_CAP, IO_TIMEOUT_MS)
        except usb.core.USBError as e:
            if _is_timeout(e):
                return True
            if _is_overflow(e):
                return False
            raise
    return False


def _retryable_op(op):
    """Nur seiteneffektfreie Generic-Ops wiederholen. OP21 läuft separat
    als Peek+ACK; 0x46 liest clear-on-read IR, 0x25/0x23 haben Effekte."""
    return op in (0x33, 0x48)


def _reset_last_reply(dev):
    """Diagnose-State fuer Timeout-Ursache und Partial-Messungen."""
    dev._xlcan_last_op = None
    dev._xlcan_last_got = 0
    dev._xlcan_last_reply_op = None
    dev._xlcan_last_reply_len = None
    dev._xlcan_last_read_timeout = False
    dev._xlcan_last_write_error = None
    dev._xlcan_last_error = None


def _send_op_once(dev, op, payload, *, read_timeout_ms=None,
                  reply_budget_s=None):
    """Bewaehrte Transportlogik (ep0_probe.py): Kommando senden,
    Antwort akkumulieren, 0x90-Marker + op-Echo pruefen."""
    _reset_last_reply(dev)
    dev._xlcan_last_op = op
    if read_timeout_ms is None:
        read_timeout_ms = IO_TIMEOUT_MS
    if reply_budget_s is None:
        reply_budget_s = REPLY_BUDGET_S
    cmd = struct.pack("<HHI", op, 0, len(payload)) + payload
    try:
        dev.write(EP_OUT, cmd, IO_TIMEOUT_MS)
    except usb.core.USBError as e:
        dev._xlcan_last_write_error = e
        raise
    buf = b""
    marker_dumped = False
    deadline = time.monotonic() + reply_budget_s
    while time.monotonic() < deadline:
        if len(buf) >= REPLY_CAP:
            if op in (0x47, 0x50):
                _rawdump(dev, op, buf)
            log("WARN: Antwortpuffer voll (%d B)" % len(buf))
            return None
        try:
            # Niemals exakt 64 B lesen: bei vollem Paket droht EOVERFLOW.
            # Der volle Restbudget-Read darf mehrere Pakete zusammenfassen
            # und endet sauber am Short-Packet (Treiber-v0.1l-Analogie).
            chunk = bytes(dev.read(EP_IN, REPLY_CAP - len(buf),
                                   read_timeout_ms))
        except usb.core.USBError as e:
            if _is_timeout(e):
                dev._xlcan_last_read_timeout = True
                break
            raise
        buf += chunk
        dev._xlcan_last_got = len(buf)
        if (not marker_dumped and len(buf) >= 2 and
                buf[0:2] != b"\x90\x00"):
            _rawdump(dev, op, buf)
            marker_dumped = True
        if len(buf) >= 16 and buf[0:2] == b"\x90\x00":
            (rop,) = struct.unpack_from("<H", buf, 4)
            (rlen,) = struct.unpack_from("<I", buf, 12)
            dev._xlcan_last_reply_op = rop
            dev._xlcan_last_reply_len = rlen
            if rop != op:
                _rawdump(dev, op, buf)
                log("WARN: Op-Mismatch (0x%04X statt 0x%04X) — Desync?" %
                    (rop, op))
                return None
            if rlen > REPLY_CAP - 16:
                if op in (0x47, 0x50):
                    _rawdump(dev, op, buf)
                log("WARN: ungueltige Reply-Laenge %u" % rlen)
                return None
            if len(buf) >= 16 + rlen:
                return buf
    if buf:
        _rawdump(dev, op, buf)
    if len(buf) >= 16:
        log("WARN: Antwort unvollstaendig (%d B)" % len(buf))
    return None


def _v020_pump(dev):
    """Pro Device genau eine Request-/ACK-Sequenz fuer OP 0x21."""
    pump = getattr(dev, "_xlcan_v020_pump", None)
    if pump is not None:
        return pump

    def write(cmd):
        try:
            return dev.write(EP_OUT, cmd, IO_TIMEOUT_MS)
        except usb.core.USBError as e:
            dev._xlcan_last_write_error = e
            raise

    def read(timeout_ms):
        try:
            chunk = bytes(dev.read(EP_IN, REPLY_CAP, timeout_ms))
        except usb.core.USBError as e:
            if _is_timeout(e):
                dev._xlcan_last_read_timeout = True
                raise TimeoutError() from e
            raise
        dev._xlcan_last_got = getattr(dev, "_xlcan_last_got", 0) + len(chunk)
        return chunk

    pump = v020.PeekAckPump(write, read)
    dev._xlcan_v020_pump = pump
    return pump


def validate_rx_reply(reply):
    """Validate OP21 framing and every record before consumer/ACK."""
    if reply is None or len(reply) < v020.REPLY_HDR_LEN:
        raise ValueError("short OP21 reply")
    op, errcode, _request_id = struct.unpack_from("<HHI", reply, 0)
    if op != v020.OP_RX_REPLY or errcode != 0:
        raise ValueError("OP21 op/errcode mismatch")
    n = reply[8]
    if n > v020.MAX_RECORDS or len(reply) != 9 + n * v020.RECORD_LEN:
        raise ValueError("OP21 count/length mismatch")
    for k in range(n):
        rec = reply[9 + k * 20:9 + (k + 1) * 20]
        if rec[7] > 8:
            raise ValueError("OP21 invalid DLC %u" % rec[7])
    return n


def ack_rx(dev, reply):
    """ACK only after the consumer accepted all records of this reply."""
    pump = getattr(dev, "_xlcan_v020_pump", None)
    if pump is None:
        raise ValueError("OP21 ACK without pump")
    request_id = struct.unpack_from("<I", reply, 4)[0]
    pump.ack(v020.parse_reply(reply, request_id))


def _log_delivered_records(records):
    """Final-drain default consumer: validate and log instead of discard."""
    for rec in records:
        if len(rec) != 20 or rec[7] > 8:
            raise ValueError("invalid final-drain record")
        ltick, ch, ext, rtr, dlc, cid = struct.unpack_from("<IBBBBI", rec, 0)
        log("RX final-drain: tick=%d ch=%d id=0x%X ext=%d rtr=%d dlc=%d "
            "data=%s" % (ltick, ch, cid, ext, rtr, dlc,
                         rec[12:12 + dlc].hex().upper()))


def _send_op21(dev, read_timeout_ms):
    """OP21 exclusively via bounded Peek+ACK; never via generic 0x90 retry."""
    pump = _v020_pump(dev)
    try:
        reply = pump.poll(timeout_ms=(read_timeout_ms or
                                     v020.DEFAULT_TIMEOUT_MS))
    except v020.PeekAckTimeout:
        dev._xlcan_last_read_timeout = True
        dev._xlcan_desync = True  # late reply quarantine before the next op
        return None
    except v020.PeekAckReplyError as e:
        dev._xlcan_last_error = str(e)
        log("WARN: OP21 Reply-Validierung: %s" % e)
        dev._xlcan_desync = True
        return None
    except v020.PeekAckError as e:
        dev._xlcan_last_error = str(e)
        dev._xlcan_last_read_timeout = False
        log("WARN: OP21 Transport: %s" % e)
        dev._xlcan_desync = True
        return None
    try:
        validate_rx_reply(reply.raw)
    except ValueError as e:
        dev._xlcan_last_error = str(e)
        dev._xlcan_desync = True
        log("WARN: OP21 Record-Validierung: %s" % e)
        return None
    dev._xlcan_last_got = len(reply.raw)
    dev._xlcan_last_reply_op = 0x21
    dev._xlcan_last_reply_len = len(reply.raw) - v020.REPLY_HDR_LEN
    return reply.raw


def _v020_finish_rx(dev, deliver=None):
    """Vor finalem 0x46/Ident: consumern und bis bestätigtem n=0 drainen."""
    # Auch ein Lauf ohne vorherigen RX-Poll muss einen etwaigen FW-Stage
    # aus einer frueheren Session durch einen echten n=0-Reply ausschliessen.
    pump = _v020_pump(dev)
    if deliver is None:
        deliver = _log_delivered_records
    if getattr(dev, "_xlcan_desync", False):
        if not _drain_in(dev):
            return False
        pump.abort()  # Quarantaene abgeschlossen, aber niemals ACK nachholen
        dev._xlcan_desync = False
    try:
        pump.drain_until_empty(timeout_ms=v020.DEFAULT_TIMEOUT_MS,
                               deliver=deliver)
    except (v020.PeekAckError, usb.core.USBError, ValueError) as e:
        log("WARN: OP21 Abschluss-Drain: %s" % e)
        dev._xlcan_desync = True
        return False
    return True


def send_op(dev, op, payload=b"", *, read_timeout_ms=None,
            reply_budget_s=None):
    """Generic Ops mit einem Retry; OP21 separat als idempotenter Peek+ACK."""
    _reset_last_reply(dev)
    if getattr(dev, "_xlcan_desync", False):
        log("WARN: Transport desynchronisiert — Drain vor neuem Kommando")
        if not _drain_in(dev):
            return None
        pump = getattr(dev, "_xlcan_v020_pump", None)
        if pump is not None:
            pump.abort()  # nur Host-Korrelation nach Quarantaene loeschen
        dev._xlcan_desync = False

    if op == 0x21:
        if payload:
            raise ValueError("OP21 v0.20 accepts no additional payload")
        dev._xlcan_last_op = op
        return _send_op21(dev, read_timeout_ms)

    for attempt in range(2):
        try:
            return _send_op_once(
                dev, op, payload, read_timeout_ms=read_timeout_ms,
                reply_budget_s=reply_budget_s)
        except usb.core.USBError as e:
            if _is_flood_write(dev, e):
                raise
            if not _is_overflow(e):
                raise
            if attempt == 1:
                log("WARN: EOVERFLOW auch nach dem einmaligen Retry")
                if not _drain_in(dev):
                    dev._xlcan_desync = True
                return None
            log("WARN: EOVERFLOW — EP_IN drainen")
            if not _drain_in(dev):
                dev._xlcan_desync = True
                log("WARN: Drain nicht sauber abgeschlossen — kein Retry")
                return None
            if not _retryable_op(op):
                log("WARN: Op 0x%02X nicht idempotent — kein Kommando-Retry" % op)
                return None
            log("WARN: genau ein Retry fuer seiteneffektfreien Op 0x%02X" % op)
    return None


def _is_idle_rx(dev, r):
    """v0.20: Leerer Ring ist ein gueltiger n=0-Reply, niemals got=0.

    Die Funktion bleibt fuer Aufrufer-Kompatibilitaet, klassifiziert aber
    keinen Timeout mehr als Idle. Idle wird am Reply mit n==0 erkannt.
    """
    return False


def tx_payload_from_slcan(line):
    """t/T/r/R-Notation in den festen 16-B-op-0x23-Payload umwandeln."""
    text = line.strip()
    if not text or text[0] not in "tTrR":
        raise ValueError("erwartet t/T/r/R mit hexadezimaler CAN-ID")
    ext = text[0] in "TR"
    rtr = text[0] in "rR"
    nid = 8 if ext else 3
    if len(text) < 1 + nid + 1:
        raise ValueError("ID/DLC unvollstaendig")
    id_text = text[1:1 + nid]
    dlc_text = text[1 + nid]
    data_text = text[2 + nid:]
    if any(c not in "0123456789abcdefABCDEF"
           for c in id_text + dlc_text + data_text):
        raise ValueError("nur Hex-Ziffern sind zulaessig")
    can_id = int(id_text, 16)
    dlc = int(dlc_text, 16)
    if can_id > (0x1FFFFFFF if ext else 0x7FF):
        raise ValueError("CAN-ID ausserhalb des zulaessigen Bereichs")
    if dlc > 8:
        raise ValueError("DLC groesser als 8")
    if rtr:
        if data_text:
            raise ValueError("RTR-Frames haben keine Datenbytes")
        data = b""
    else:
        if len(data_text) != 2 * dlc:
            raise ValueError("Datenlaenge passt nicht zum DLC")
        data = bytes.fromhex(data_text)
    payload = struct.pack("<BBBBI8s", int(ext), int(rtr), dlc, 0,
                          can_id, data.ljust(8, b"\0"))
    assert len(payload) == 16
    return payload


def read_tx_trace(dev, ch=0):
    """Optionalen op-0x48-Snapshot lesen; alte FW darf ihn verweigern."""
    r = send_op(dev, 0x48, bytes([ch]))
    if r is None or len(r) < 16 + 16:
        return None
    p = r[16:]
    return {
        "seq": struct.unpack_from("<I", p, 0)[0],
        "sr": p[4], "ir": p[5], "ecc": p[6], "err": p[7],
        "tec_before": p[8], "tec_after": p[9], "rxerr": p[10],
        "rc": struct.unpack_from("<b", p, 11)[0],
        "polls": p[12], "valid": p[13],
    }


def tx_trace_text(t):
    if t is None:
        return "trace=unavailable"
    return ("trace_seq=%u sr=0x%02X ir=0x%02X ecc=0x%02X err=%u "
            "tec=%u->%u rxerr=%u completion_rc=%d polls=%u valid=%u" %
            (t["seq"], t["sr"], t["ir"], t["ecc"], t["err"],
             t["tec_before"], t["tec_after"], t["rxerr"], t["rc"],
             t["polls"], t["valid"]))


def log_tx_trace(dev, ch=0):
    t = read_tx_trace(dev, ch)
    log("TXTRACE: " + tx_trace_text(t))
    return t


def _usb_rc(error):
    rc = getattr(error, "errno", None)
    if rc is None:
        rc = getattr(error, "backend_error_code", None)
    return -1 if rc is None else rc


def _is_flood_write(dev, error):
    return (getattr(dev, "_xlcan_flood_watch", False) and
            getattr(dev, "_xlcan_last_write_error", None) is error)


def _reply_layout_ok(dev, op, r, payload_len):
    """Header und exakte Gesamtlaenge fuer die neuen Diagnoseops pruefen."""
    if r is None:
        return False
    valid = len(r) == 16 + payload_len
    if valid:
        valid = (r[0:2] == b"\x90\x00" and
                 struct.unpack_from("<H", r, 4)[0] == op and
                 struct.unpack_from("<I", r, 12)[0] == payload_len)
    if not valid:
        _rawdump(dev, op, r)
    return valid


def log_tctx(dev, ms=None):
    """0x47-Transportfenster ausgeben; Fehler nur diagnostisch melden."""
    prefix = "" if ms is None else "FW ms=%d: " % ms
    try:
        r = send_op(dev, 0x47)
    except usb.core.USBError as e:
        if _is_flood_write(dev, e):
            raise
        log(prefix + "TCTX: FEHLER (rc=%s)" % _usb_rc(e))
        return None
    if r is None:
        log(prefix + "TCTX: FEHLER (rc=-1)")
        return None
    if not _reply_layout_ok(dev, 0x47, r, 44):
        log(prefix + "TCTX: FEHLER (rc=-2)")
        return None

    p = r[16:]
    cap, f004, off, pen, act = struct.unpack_from("<IIIII", p, 4)
    ring = struct.unpack_from("<BBB", p, 41)
    log(prefix +
        "TCTX: cap=0x%08x f004=0x%08x off=%u pen=%u act=%u ring=%u/%u/%u" %
        (cap, f004, off, pen, act, ring[0], ring[1], ring[2]))

    plausible = (off <= REPLY_CAP and pen <= REPLY_CAP and
                 act in (0, 1) and all(v < 16 for v in ring))
    if (not plausible and
            not getattr(dev, "_xlcan_tctx_paydump_done", False)):
        log(prefix + "TCTX: PAYDUMP " + p.hex())
        dev._xlcan_tctx_paydump_done = True
    return p


def measure_p50(dev, n=200, ms=None):
    """0x50 vermessen (u16-N); got zaehlt nur zuordenbare 0x50-Bytes."""
    prefix = "" if ms is None else "FW ms=%d: " % ms
    expected = 16 + n
    rc = 0
    _reset_last_reply(dev)
    try:
        r = send_op(dev, 0x50, struct.pack("<H", n))
    except usb.core.USBError as e:
        if _is_flood_write(dev, e):
            raise
        r = None
        rc = _usb_rc(e)
    if r is None and rc == 0:
        rc = -1
    if r is not None:
        got = len(r)
    elif (getattr(dev, "_xlcan_last_op", None) == 0x50 and
          getattr(dev, "_xlcan_last_reply_op", None) == 0x50 and
          getattr(dev, "_xlcan_last_reply_len", None) == n):
        got = getattr(dev, "_xlcan_last_got", 0)
    else:
        got = 0
    log(prefix + "P50 N=%d: got=%d B (erwartet %d) drop=%d B" %
        (n, got, expected, expected - got))
    if rc != 0:
        log(prefix + "P50 N=%d: FEHLER (rc=%s)" % (n, rc))
        return None
    if not _reply_layout_ok(dev, 0x50, r, n):
        log(prefix + "P50 N=%d: FEHLER (rc=-2)" % n)
        return None
    return r


def monitor(dev, seconds, poll_ms, tx_payload=None, tx_every=0.0,
            flood_watch=False):
    """RX-Monitor mit Idle-Erkennung; optional dichte ms-Flut-Timeline."""
    delivered = 0                 # Frames, die wir aus 0x21 geholt haben
    delivered_at_diag = 0
    fw_rx = None                  # 0x46-rx_count-Baseline
    lost_total = 0
    polls = empty = timeouts = 0
    idle_polls = 0
    t0 = time.monotonic()
    end = t0 + seconds
    next_diag = t0
    next_tx = t0 + (tx_every if tx_every else 1e9)
    interrupted = False
    p50_done = False
    next_tctx = t0
    next_rx = t0
    fw_stumm_logged = False
    dev._xlcan_flood_watch = flood_watch
    dev._xlcan_flood_dead_ms = None

    def ms_now():
        return int((time.monotonic() - t0) * 1000)

    def event_log(message):
        if flood_watch:
            log("FW ms=%d: %s" % (ms_now(), message))
        else:
            log(message)

    def dump_records(r):
        nonlocal delivered
        n = r[8]
        for k in range(n):
            rec = r[9 + 20 * k:9 + 20 * (k + 1)]
            ltick, ch, ext, rtr, dlc, cid = struct.unpack_from(
                "<IBBBBI", rec, 0)
            data = rec[12:12 + dlc]
            prefix = "FW ms=%d: " % ms_now() if flood_watch else "  "
            log(prefix + "RX: tick=%d ch=%d id=0x%X ext=%d rtr=%d dlc=%d "
                "data=%s" % (ltick, ch, cid, ext, rtr, dlc,
                             data.hex().upper()))
        delivered += n
        return n

    log("Monitor: %.0f s, Poll %d ms%s" %
        (seconds, poll_ms,
         ", TX alle %.1f s" % tx_every if tx_payload and tx_every else ""))
    try:
        while time.monotonic() < end:
            now = time.monotonic()

            # Diagnosezyklus: normal 1 s, flood-watch alle 20 ms.
            if now >= next_diag:
                next_diag = now + (0.020 if flood_watch else 1.0)
                r = send_op(dev, 0x46, b"\0")
                if not flood_watch and r is not None and len(r) >= 16 + 42:
                    p = r[16:]
                    txc, rxc, bo = struct.unpack_from("<III", p, 4)
                    (last_txrc,) = struct.unpack_from("<i", p, 19)
                    lost = 0
                    if fw_rx is None:
                        fw_rx = rxc
                        rx_delta = 0
                    else:
                        rx_delta = rxc - fw_rx
                        lost = rx_delta - (delivered - delivered_at_diag)
                        if lost > 0:
                            lost_total += lost
                    fw_rx = rxc
                    delivered_at_diag = delivered
                    trace = read_tx_trace(dev)
                    log("DIAG: rx=%d (+%d) tx=%d busoff=%d last_tx_rc=%d "
                        "txerr=%u rxerr=%u err=%u fw_state=%u %s "
                        "ring=%d/%d/%d lost=%d"
                        % (rxc, rx_delta, txc, bo, last_txrc, p[26], p[27],
                           p[3], p[24], tx_trace_text(trace),
                           p[16], p[17], p[18], max(0, lost)))
                if flood_watch:
                    if r is not None and len(r) >= 16 + 42:
                        p = r[16:]
                        rxc = struct.unpack_from("<I", p, 8)[0]
                        log("FW ms=%d: 0x46 ok (rx=%d fw_state=%d "
                            "ring=%u/%u/%u)" %
                            (ms_now(), rxc, p[24], p[16], p[17], p[18]))
                    elif not fw_stumm_logged:
                        fw_stumm_logged = True
                        log("FW ms=%d: 0x46 STUMM" % ms_now())
                else:
                    log_tctx(dev)
                if flood_watch:
                    tctx_now = time.monotonic()
                    if tctx_now >= next_tctx:
                        next_tctx = tctx_now + 0.500
                        log_tctx(dev, ms_now())

            # Periodischer TX (nur mit Orakel!)
            if tx_payload and now >= next_tx:
                next_tx = now + tx_every
                r = send_op(dev, 0x23, tx_payload)
                if r is None or len(r) < 17:
                    timeouts += 1
                    log("TX: keine Antwort!")
                else:
                    log("TX: Status %d (Ergebnis via DIAG last_tx_rc)"
                        % r[16])
                    log_tx_trace(dev)

            # RX-Poll: n=0 ist eine gueltige Leer-Antwort; got=0 nach
            # bounded Retry ist ein Transport-Timeout und kein Idle.
            rx_now = time.monotonic()
            if not flood_watch or rx_now >= next_rx:
                if flood_watch:
                    next_rx = rx_now + 0.020
                r = send_op(dev, 0x21, read_timeout_ms=30)
                if r is None or len(r) < v020.REPLY_HDR_LEN:
                    timeouts += 1
                    event_log("0x21: keine Antwort nach Peek+ACK-Retry")
                    if not p50_done:
                        p50_done = True
                        measure_p50(dev, 200,
                                    ms_now() if flood_watch else None)
                else:
                    polls += 1
                    n = r[8]
                    if n:
                        dump_records(r)
                    else:
                        empty += 1
                        idle_polls += 1
                    ack_rx(dev, r)
            time.sleep(0.001 if flood_watch else poll_ms / 1000.0)
    except usb.core.USBError as e:
        if not _is_flood_write(dev, e):
            raise
        dead_ms = ms_now()
        dev._xlcan_flood_dead_ms = dead_ms
        log("FW ms=%d: EP_OUT-TOD (write rc=%s)" %
            (dead_ms, _usb_rc(e)))
    except KeyboardInterrupt:
        interrupted = True
        log("Strg-C — sauberer Abbruch")

    rate = delivered / max(0.001, time.monotonic() - t0)
    print()
    log("SUMMARY: %d Frames empfangen (%.1f/s), %d Polls (%d leer), "
        "%d Timeouts, idle_polls=%d, %d Frames verloren (Ring-Overflow)%s" %
        (delivered, rate, polls, empty, timeouts, idle_polls, lost_total,
         ", Strg-C" if interrupted else ""))
    dev._xlcan_flood_watch = False
    return delivered, lost_total, timeouts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bitrate", type=int, help="op 0x25: Bitrate setzen")
    ap.add_argument("--listen-only", action="store_true",
                    help="op 0x25: Listen-Only-Flag")
    ap.add_argument("--clear-counters", action="store_true",
                    help="op 0x24: TEC/REC des Kanals nullen und via 0x46 pruefen")
    ap.add_argument("--channel", type=int, choices=(0, 1), default=0,
                    help="Kanal fuer --clear-counters (default 0)")
    ap.add_argument("--tx", metavar="SLCAN",
                    help="t/T/r/R-Notation als op 0x23 senden, "
                         "z. B. 't1234DEADBEEF'")
    ap.add_argument("--rx", type=int, default=0, metavar="N",
                    help="op 0x21: N Polls mit Record-Dump")
    ap.add_argument("--monitor", type=float, default=0.0, metavar="SEK",
                    help="Dauerbetrieb: SEK Sekunden RX-Poll + 1s-Diagnose-"
                         "Zyklus (candump-aehnlich, ohne Kernelmodul)")
    ap.add_argument("--poll-ms", type=int, default=10,
                    help="RX-Pollintervall im Monitor-Modus (ms, default 10)")
    ap.add_argument("--flood-watch", action="store_true",
                    help="dichte ms-Timeline: 0x46/0x21 alle 20 ms, "
                         "TCTX alle 500 ms, sauberer EP_OUT-TOD-Abbruch")
    ap.add_argument("--tx-every", type=float, default=0.0, metavar="SEK",
                    help="im Monitor-Modus alle SEK Sekunden --tx senden "
                         "(NUR mit Orakel-Setup!)")
    args = ap.parse_args()

    tx_payload = None
    if args.tx:
        try:
            tx_payload = tx_payload_from_slcan(args.tx)
        except ValueError as e:
            log("FEHLER: --tx: %s" % e)
            sys.exit(1)

    dev = attach()
    urteil = []

    # 0x33 Ident
    r = send_op(dev, 0x33)
    if r is None:
        log("URTEIL: ROT — op 0x33 ohne Antwort (Transport tot?)")
        sys.exit(3)
    ident = reply_ident(r)
    log("Ident: %s" % (ident or "<ungueltig>"))
    if ident == EXPECTED_IDENT:
        urteil.append("0x33 GRUEN")
    else:
        log("URTEIL: ROT — Ident '%s', erwartet exakt '%s'" %
            (ident, EXPECTED_IDENT))
        sys.exit(3)

    # 0x25 Konfig (optional)
    if args.bitrate:
        flags = 1 if args.listen_only else 0
        r = send_op(dev, 0x25, struct.pack("<IIB", args.bitrate, flags, 0))
        ok = r is not None and len(r) >= 17 and r[16] == 0
        log("op 0x25 bitrate=%d listen=%d: %s" %
            (args.bitrate, flags, "GRUEN" if ok else "FEHLER"))
        urteil.append("0x25 %s" % ("GRUEN" if ok else "ROT"))
        if not ok:
            sys.exit(3)
        alive_ident = reply_ident(send_op(dev, 0x33))
        alive = alive_ident == EXPECTED_IDENT
        log("op 0x33 nach 0x25: %s (Ident: %s)" %
            ("GRUEN" if alive else "FEHLER", alive_ident))
        urteil.append("0x33 nach 0x25 %s" % ("GRUEN" if alive else "ROT"))
        if not alive:
            sys.exit(3)

    # 0x24 Error-Counter-Reset (optional), danach 0x46-Kontrolle
    if args.clear_counters:
        ch = args.channel
        r = send_op(dev, 0x24, bytes([ch]))
        rc = r[16] if r is not None and len(r) >= 17 else -1
        log("op 0x24 clear counters ch=%d: rc=%d" % (ch, rc))

        r = send_op(dev, 0x46, bytes([ch]))
        txerr = rxerr = None
        if r is not None and len(r) >= 16 + 42:
            p = r[16:]
            txerr, rxerr = p[26], p[27]
        log("op 0x46 nach Reset: txerr=%s rxerr=%s" % (txerr, rxerr))
        ok = rc == 0 and txerr == 0 and rxerr == 0
        urteil.append("0x24 %s" % ("GRUEN" if ok else "ROT"))
        if not ok:
            sys.exit(3)

    # 0x23 TX (optional — Orakel-Disziplin!)
    if tx_payload is not None:
        r = send_op(dev, 0x23, tx_payload)
        if r is None or len(r) < 17:
            log("op 0x23: keine/zu kurze Antwort")
            urteil.append("0x23 ROT")
        else:
            st = r[16]
            log("op 0x23 '%s': Status %d (0=geparst, 2=reject; "
                "Sende-Ergebnis nur via 0x46 last_tx_rc)" %
                (args.tx.strip(), st))
            urteil.append("0x23 %s" % ("GRUEN" if st == 0 else "GELB"))
            if st == 0:
                log_tx_trace(dev)

    # 0x21 RX-Poll (optional)
    if args.rx:
        for i in range(args.rx):
            r = send_op(dev, 0x21)
            if r is None or len(r) < v020.REPLY_HDR_LEN:
                log("op 0x21 Poll %d: keine Antwort" % i)
                urteil.append("0x21 ROT")
                break
            n = r[8]
            if n:
                for k in range(n):
                    rec = r[9 + 20 * k:9 + 20 * (k + 1)]
                    ltick, ch, ext, rtr, dlc, cid = struct.unpack_from(
                        "<IBBBBI", rec, 0)
                    data = rec[12:12 + dlc]
                    log("  RX: tick=%d ch=%d id=0x%X ext=%d rtr=%d "
                        "dlc=%d data=%s" %
                        (ltick, ch, cid, ext, rtr, dlc,
                         data.hex().upper()))
            else:
                time.sleep(0.2)
            ack_rx(dev, r)
        urteil.append("0x21 GRUEN" if r is not None else "0x21 ROT")

    # Monitor-Modus: Dauerbetrieb (die Treiber-Schleife in Python)
    if args.monitor:
        if args.tx_every and not args.tx:
            log("FEHLER: --tx-every braucht --tx (Orakel-Disziplin)")
            sys.exit(1)
        monitor_tx_payload = tx_payload if args.tx and args.tx_every else None
        _, lost, to = monitor(dev, args.monitor, args.poll_ms,
                              monitor_tx_payload, args.tx_every,
                              flood_watch=args.flood_watch)
        dead_ms = getattr(dev, "_xlcan_flood_dead_ms", None)
        if dead_ms is not None:
            urteil.append("MONITOR ROT — Flut-Tod bei ms=%d" % dead_ms)
        else:
            urteil.append("MONITOR GRUEN" if to == 0 else "MONITOR GELB")
        if lost > 0:
            log("HINWEIS: %d Frames im FW-Ring verloren — beim Treiber "
                "waere das rx_dropped (fast_poll_ms senken hilft)" % lost)

    # Vor finalem 0x46 muss der letzte Peek mit n=0 bestaetigt sein.
    rx_clean = _v020_finish_rx(dev)
    if not rx_clean:
        urteil.append("0x21 Abschluss-Drain ROT")
    # 0x46 Diagnose (nicht nach Flut-Tod oder offenem/unsauberem Stage)
    r = (None if (not rx_clean or
                  getattr(dev, "_xlcan_flood_dead_ms", None) is not None)
         else send_op(dev, 0x46, b"\0"))
    if r is not None and len(r) >= 16 + 42:
        p = r[16:]
        err = p[3]
        fw_state = p[24]
        txc, rxc, bo = struct.unpack_from("<III", p, 4)
        (last_txrc,) = struct.unpack_from("<i", p, 19)
        trace = read_tx_trace(dev)
        log("op 0x46: err=%d fw_state=%d tx=%d rx=%d busoff=%d "
            "last_tx_rc=%d txerr=%u rxerr=%u %s ring=%d/%d/%d" %
            (err, fw_state, txc, rxc, bo, last_txrc, p[26], p[27],
             tx_trace_text(trace), p[16], p[17], p[18]))
        urteil.append("0x46 GRUEN")
    else:
        urteil.append("0x46 ROT")

    usb.util.dispose_resources(dev)
    print("URTEIL: " + ", ".join(urteil))
    print("D0 %s" % ("GRUEN — Treiber darf geladen werden"
                     if all("GRUEN" in u or "GELB" in u for u in urteil)
                     else "ROT — Treiber NICHT laden, Report schicken"))


if __name__ == "__main__":
    main()
