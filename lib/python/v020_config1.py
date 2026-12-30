#!/usr/bin/env python3
"""v0.21 A1: normal openfw release in USB config 1, with CAN oracle D3/D4.

OP 0x21 uses Peek+ACK.  The load never calls set_configuration.  The only
stop is the agreed HOST stop of the RX pump; op 0x25 has no FW stop.
"""
import argparse
import csv
import hashlib
import re
import struct
import subprocess
import sys
import time
from collections import Counter, defaultdict
from pathlib import Path

import usb.core
import usb.util

import fwloader

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "kernel/xlcan/test/hardware"))
import xlcan_probe as wire  # noqa: E402

EXPECTED_IDENT = "openfw cancase-openfw v0.21"
# Reproducible v0.21 release build: 37368 B.
NORMAL_BUILD_MD5 = "a85793d985639ef1bd4e0265b54ea366"
ORACLE_ID = 0x7A1
ORACLE_DATA = tuple(bytes([seq]) + b"\xA5" * 7 for seq in range(50))
D4_SLCAN = "t1234DEADBEEF"
RX_REC_LEN = 20
RXQ_SLOTS = 16


def log(msg):
    print("[v0.21-A1 %s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def open_device(config_value):
    """Claim interface 0; Config 1 refuses every set_configuration call."""
    last = None
    for _ in range(40):
        dev = usb.core.find(idVendor=fwloader.VID, idProduct=fwloader.PID)
        if dev is None:
            raise RuntimeError("CANcase XL not found; fresh-plug boot mode required")
        try:
            if dev.is_kernel_driver_active(0):
                dev.detach_kernel_driver(0)
            cfg = dev.get_active_configuration()
            active = cfg.bConfigurationValue
            if active != config_value:
                raise RuntimeError(
                    "active USB config %d != requested %d; refusing "
                    "set_configuration" % (active, config_value))
            usb.util.claim_interface(dev, cfg.interfaces()[0])
            return dev
        except RuntimeError:
            raise
        except usb.core.USBError as exc:
            last = exc
            time.sleep(0.5)
    raise RuntimeError("could not claim interface: %s" % last)


def drain_for(dev, duration_s):
    """Bounded IN drain only at documented load/quarantine points."""
    deadline = time.monotonic() + duration_s
    total = 0
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            total += len(dev.read(fwloader.EP_IN, 512, timeout=max(
                1, min(50, int(remaining * 1000)))))
        except usb.core.USBError:
            pass
    log("drain %.3f s: %d byte(s) discarded" % (duration_s, total))


def parse_rx_reply(reply):
    """Validate the v0.20 9 B OP21 reply and decode its 20 B records.

    request_id correlation has already been enforced by wire.send_op()'s
    PeekAckPump; this parser independently rechecks op/error/count/length.
    """
    if reply is None or len(reply) < wire.v020.REPLY_HDR_LEN:
        raise ValueError("short RX reply")
    op, errcode, _request_id = struct.unpack_from("<HHI", reply, 0)
    if op != wire.v020.OP_RX_REPLY:
        raise ValueError("RX opcode mismatch 0x%04X" % op)
    if errcode != 0:
        raise ValueError("RX errcode %u" % errcode)
    n = reply[8]
    if n > RXQ_SLOTS:
        raise ValueError("RX count %u > %u" % (n, RXQ_SLOTS))
    expected_len = wire.v020.REPLY_HDR_LEN + n * RX_REC_LEN
    if len(reply) != expected_len:
        raise ValueError("RX total-length mismatch/trailing bytes")
    records = []
    for k in range(n):
        rec = reply[9 + k * RX_REC_LEN:9 + (k + 1) * RX_REC_LEN]
        ltick, ch, ext, rtr, dlc, cid = struct.unpack_from("<IBBBBI", rec, 0)
        if dlc > 8:
            raise ValueError("RX DLC %u > 8" % dlc)
        records.append({
            "tick": ltick, "ch": ch, "ext": ext, "rtr": rtr,
            "dlc": dlc, "id": cid, "data": bytes(rec[12:12 + dlc]),
        })
    return records


def config_reply_ok(reply):
    return (reply is not None and len(reply) == 17 and
            reply[0:2] == b"\x90\x00" and
            struct.unpack_from("<H", reply, 4)[0] == 0x25 and
            reply[2] == 0 and struct.unpack_from("<I", reply, 12)[0] == 1 and
            reply[16] == 0)


def tx_reply_ok(reply):
    return (reply is not None and len(reply) == 17 and
            reply[0:2] == b"\x90\x00" and
            struct.unpack_from("<H", reply, 4)[0] == 0x23 and
            reply[2] == 0 and struct.unpack_from("<I", reply, 12)[0] == 1 and
            reply[16] == 0)


def parse_oracle_verdict(text):
    match = re.search(
        r"ORAKEL-URTEIL: (GRUEN|ROT) \(Treffer=(\d+), erwartet 1; "
        r"Hintergrund=(\d+)\)", text)
    if not match:
        return None
    return {
        "verdict": match.group(1),
        "hits": int(match.group(2)),
        "background": int(match.group(3)),
    }


def parse_diag_reply(reply):
    if reply is None or len(reply) != 16 + 42:
        raise ValueError("invalid 0x46 reply length")
    if reply[0:2] != b"\x90\x00" or struct.unpack_from("<H", reply, 4)[0] != 0x46:
        raise ValueError("0x46 marker/op mismatch")
    if reply[2] != 0 or struct.unpack_from("<I", reply, 12)[0] != 42:
        raise ValueError("0x46 header/status mismatch")
    p = reply[16:]
    tx_count, rx_count, busoff_count = struct.unpack_from("<III", p, 4)
    last_tx_rc = struct.unpack_from("<i", p, 19)[0]
    overrun_count = struct.unpack_from("<I", p, 38)[0]
    return {
        "err": p[3], "tx_count": tx_count, "rx_count": rx_count,
        "busoff_count": busoff_count, "last_tx_rc": last_tx_rc,
        "fw_state": p[24], "txerr": p[26], "rxerr": p[27],
        "overrun_count": overrun_count,
    }


def final_diag_ok(diag):
    return (diag["err"] == 0 and diag["busoff_count"] == 0 and
            diag["last_tx_rc"] == 0 and diag["txerr"] == 0 and
            diag["rxerr"] == 0 and diag["overrun_count"] == 0 and
            diag["tx_count"] == 1 and diag["rx_count"] == 50 and
            diag["fw_state"] == 4)


def parse_ident_reply(reply, expected):
    """Strict runtime ident: marker/op/status and exact declared length."""
    if reply is None or len(reply) < 16:
        return None
    if (reply[0:2] != b"\x90\x00" or reply[2] != 0 or
            struct.unpack_from("<H", reply, 4)[0] != 0x33):
        return None
    payload_len = struct.unpack_from("<I", reply, 12)[0]
    if payload_len == 0 or len(reply) != 16 + payload_len:
        return None
    ident = reply[16:].decode("ascii", "replace")
    return ident if ident == expected else None


def active_config_value(dev):
    cfg = dev.get_active_configuration()
    return None if cfg is None else cfg.bConfigurationValue


class RxPumpStats:
    def __init__(self):
        self.phase = "D3"
        self.polls = 0
        self.idle_polls = 0
        self.transport_errors = 0
        self.d3_counts = Counter()
        self.d3_ticks = defaultdict(list)
        self.d3_unexpected = []
        self.d4_records = []
        self.late_records = 0

    def add_records(self, records):
        for rec in records:
            if self.phase == "D4":
                self.d4_records.append(rec)
                continue
            expected_seq = None
            if (rec["ch"] == 0 and rec["ext"] == 0 and rec["rtr"] == 0 and
                    rec["id"] == ORACLE_ID and rec["dlc"] == 8 and
                    len(rec["data"]) == 8):
                seq = rec["data"][0]
                if 0 <= seq < 50 and rec["data"] == ORACLE_DATA[seq]:
                    expected_seq = seq
            if expected_seq is None:
                self.d3_unexpected.append(rec)
            else:
                self.d3_counts[expected_seq] += 1
                self.d3_ticks[expected_seq].append(rec["tick"])

    def d3_ok(self):
        return (all(self.d3_counts[seq] == 1 for seq in range(50)) and
                not self.d3_unexpected and self.transport_errors == 0)


def ident_with_retries(dev, expected, attempts=4):
    last = None
    for attempt in range(attempts):
        reply = wire.send_op(dev, 0x33, read_timeout_ms=200, reply_budget_s=1.0)
        ident = parse_ident_reply(reply, expected)
        if ident is not None:
            log("Runtime-Ident: %s" % ident)
            return ident
        last = wire.reply_ident(reply)
        log("Ident-Versuch %d/%d ohne erwartetes Runtime-Reply (%r)" %
            (attempt + 1, attempts, last))
        if attempt + 1 < attempts:
            if not wire._drain_in(dev):
                raise RuntimeError("Ident-Desync: EP_IN nicht sauber drainbar")
            dev._xlcan_desync = False
            time.sleep(0.2)
    raise RuntimeError("Runtime-Ident fehlgeschlagen: %r" % last)


def poll_rx_once(dev, stats):
    """One bounded Peek+ACK poll; n=0 is idle, got=0 after retries is error."""
    stats.polls += 1
    try:
        reply = wire.send_op(dev, 0x21, read_timeout_ms=30)
    except usb.core.USBError as exc:
        stats.transport_errors += 1
        dev._xlcan_desync = True
        log("%s/RX USB-Fehler: %s" % (stats.phase, exc))
        return
    if reply is None:
        stats.transport_errors += 1
        dev._xlcan_desync = True
        log("0x21 Fehler/Desync (got=%d, read_timeout=%s)" %
            (getattr(dev, "_xlcan_last_got", 0),
             getattr(dev, "_xlcan_last_read_timeout", False)))
        return
    if len(reply) >= wire.v020.REPLY_HDR_LEN and reply[8] == 0:
        stats.idle_polls += 1
        return
    try:
        records = parse_rx_reply(reply)
    except ValueError as exc:
        stats.transport_errors += 1
        dev._xlcan_desync = True
        log("0x21 Formatfehler: %s" % exc)
        return
    stats.add_records(records)
    for rec in records:
        log("%s RX id=0x%X ch=%u dlc=%u data=%s tick=%u" %
            (stats.phase, rec["id"], rec["ch"], rec["dlc"],
             rec["data"].hex().upper(), rec["tick"]))
    wire.ack_rx(dev, reply)


def raw_record_deliver(stats, *, late=False):
    """Build a pump deliver= callback that validates and accounts records."""
    def deliver(records):
        reply = wire.v020.build_reply(1, records)
        parsed = parse_rx_reply(reply)
        stats.add_records(parsed)
        if late:
            stats.late_records += len(parsed)
        for rec in parsed:
            log("%s RX id=0x%X ch=%u dlc=%u data=%s tick=%u" %
                (stats.phase, rec["id"], rec["ch"], rec["dlc"],
                 rec["data"].hex().upper(), rec["tick"]))
    return deliver


def start_oracle(script, port, artifact_dir, name, extra_args):
    log_path = artifact_dir / (name + ".log")
    handle = log_path.open("w")
    cmd = [sys.executable, str(script), "--port", port] + list(extra_args)
    log("Orakel start: %s" % " ".join(cmd))
    proc = subprocess.Popen(cmd, stdout=handle, stderr=subprocess.STDOUT)
    return proc, handle, log_path


def pump_oracle(dev, stats, proc, handle, log_path, artifact_dir,
                ready_callback=None, timeout_s=120.0, tail_s=1.0):
    """Poll RX while oracle runs; optional callback sends D4 after preflight."""
    started = time.monotonic()
    tail_deadline = None
    consecutive_errors = 0
    try:
        while True:
            now = time.monotonic()
            if now - started > timeout_s:
                proc.kill()
                raise RuntimeError("Orakel-/RX-Pump-Timeout nach %.1f s" % timeout_s)
            if ready_callback is not None:
                ready_callback(now)
            before = stats.transport_errors
            poll_rx_once(dev, stats)
            consecutive_errors = (consecutive_errors + 1
                                  if stats.transport_errors != before else 0)
            if consecutive_errors >= 5:
                raise RuntimeError("fuenf aufeinanderfolgende RX-Transportfehler")
            rc = proc.poll()
            if rc is not None:
                if tail_deadline is None:
                    tail_deadline = now + tail_s
                elif now >= tail_deadline:
                    return rc
            time.sleep(0.002)
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()
        handle.close()


def write_summary(path, rows):
    with path.open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["check", "expected", "actual", "ok"])
        writer.writerows(rows)


def write_d3_frames(path, stats):
    with path.open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["seq", "expected_data", "received_count", "ticks"])
        for seq in range(50):
            writer.writerow([seq, ORACLE_DATA[seq].hex().upper(),
                             stats.d3_counts[seq],
                             " ".join(str(v) for v in stats.d3_ticks[seq])])


def run(args):
    artifact_dir = Path(args.artifact_dir).resolve()
    artifact_dir.mkdir(parents=True, exist_ok=True)
    image = Path(args.image).resolve()
    oracle_script = Path(args.oracle_script).resolve()
    summary = []
    stats = RxPumpStats()
    dev = None
    runtime_started = False
    stage = "LOAD"

    def check(name, expected, actual, ok):
        summary.append([name, expected, actual, int(bool(ok))])
        log("CHECK %-30s expected=%s actual=%s => %s" %
            (name, expected, actual, "GRUEN" if ok else "ROT"))
        return bool(ok)

    try:
        image_md5 = hashlib.md5(image.read_bytes()).hexdigest()
        build_ok = check("normal_build_md5", NORMAL_BUILD_MD5, image_md5,
                         image_md5 == NORMAL_BUILD_MD5)
        if not build_ok:
            write_summary(artifact_dir / "a1_summary.csv", summary)
            log("A1 ABBRUCH: Image-MD5 entspricht nicht dem gepinnten Normal-Build")
            return 2

        dev = open_device(1)  # never calls set_configuration for config 1
        fwloader.drain(dev)
        if fwloader.query_identity(dev) != "boot":
            raise RuntimeError("Bootcode-0x33-Gate fehlgeschlagen; frischer Replug noetig")
        fwloader.identity_41(dev)
        fwloader.download(dev, image.read_bytes())
        fwloader.start(dev)
        drain_for(dev, 0.2)
        runtime_started = True
        stage = "CONFIG"
        active_config = active_config_value(dev)
        config1_ok = check("runtime_usb_config_after_start", 1, active_config,
                           active_config == 1)
        if not config1_ok:
            raise RuntimeError("Runtime ist nicht in Config 1; kein set_configuration erlaubt")
        stage = "IDENT"

        ident_with_retries(dev, EXPECTED_IDENT)
        check("runtime_ident_initial", EXPECTED_IDENT, EXPECTED_IDENT, True)
        stage = "CAN"

        # Exactly the productive xlcan_fw_config payload: nominal bitrate,
        # flags=0 (normal, NOTIFY), channel 0.  No separate raw-BTR override.
        config_payload = struct.pack("<IIB", 500000, 0, 0)
        reply = wire.send_op(dev, 0x25, config_payload,
                             read_timeout_ms=500, reply_budget_s=2.0)
        config_ok = config_reply_ok(reply)
        check("op25_config_start_ch0", "500000 flags=0 ch=0 rc=0",
              reply.hex() if reply is not None else "NO_REPLY", config_ok)
        if not config_ok:
            raise RuntimeError("0x25 Config/Start fehlgeschlagen")

        # D3: pump starts before/during oracle preflight and continues tail.
        proc, handle, log_path = start_oracle(
            oracle_script, args.oracle_port, artifact_dir, "a1_d3_oracle",
            ["--send", "50", "--interval", "0.05"])
        rc = pump_oracle(dev, stats, proc, handle, log_path, artifact_dir)
        d3_ok = stats.d3_ok() and rc == 0
        check("D3_oracle_rc", 0, rc, rc == 0)
        check("D3_frames_exactly_once", "50/50; jede Seq 1x",
              "received=%d; missing=%s; duplicates=%s" %
              (sum(stats.d3_counts.values()),
               [s for s in range(50) if stats.d3_counts[s] == 0],
               {s: stats.d3_counts[s] for s in range(50) if stats.d3_counts[s] > 1}),
              all(stats.d3_counts[s] == 1 for s in range(50)))
        check("D3_unexpected_frames", 0, len(stats.d3_unexpected),
              not stats.d3_unexpected)
        check("D3_transport_errors", 0, stats.transport_errors,
              stats.transport_errors == 0)
        write_d3_frames(artifact_dir / "a1_d3_frames.csv", stats)
        if not d3_ok:
            raise RuntimeError("D3 fehlgeschlagen")

        # D4: keep the same driver-serialized RX pump active.  Send only
        # after preflight green plus one second, as in the productive path.
        d4_error_baseline = stats.transport_errors
        stats.phase = "D4"
        proc, handle, log_path = start_oracle(
            oracle_script, args.oracle_port, artifact_dir, "a1_d4_oracle",
            ["--expect", D4_SLCAN])
        tx_state = {"ready_at": None, "sent": False, "reply": None}

        def ready_and_send(now):
            if tx_state["sent"]:
                return
            text = log_path.read_text(errors="replace")
            if "Stick-Preflight GRUEN" not in text:
                return
            if tx_state["ready_at"] is None:
                tx_state["ready_at"] = now
                log("D4 Orakel-Preflight GRUEN; TX in 1 s")
            if now - tx_state["ready_at"] >= 1.0:
                payload = wire.tx_payload_from_slcan(D4_SLCAN)
                tx_state["reply"] = wire.send_op(dev, 0x23, payload)
                tx_state["sent"] = True
                log("D4 op 0x23 gesendet: %s" %
                    (tx_state["reply"].hex()
                     if tx_state["reply"] is not None else "NO_REPLY"))

        rc = pump_oracle(dev, stats, proc, handle, log_path, artifact_dir,
                         ready_callback=ready_and_send)
        d4_text = log_path.read_text(errors="replace")
        verdict = parse_oracle_verdict(d4_text)
        tx_ok = tx_reply_ok(tx_state["reply"])
        d4_transport_errors = stats.transport_errors - d4_error_baseline
        check("D4_transport_errors", 0, d4_transport_errors,
              d4_transport_errors == 0)
        check("D4_op23_parse_accepted", "status=0 payload=0",
              tx_state["reply"].hex() if tx_state["reply"] is not None else "NOT_SENT",
              tx_ok)
        check("D4_oracle_rc", 0, rc, rc == 0)
        check("D4_oracle_verdict", "GRUEN Treffer=1 Hintergrund=0", verdict,
              verdict == {"verdict": "GRUEN", "hits": 1, "background": 0})
        if not (tx_ok and rc == 0 and d4_transport_errors == 0 and
                verdict == {"verdict": "GRUEN", "hits": 1, "background": 0}):
            raise RuntimeError("D4 fehlgeschlagen")

        # Agreed HOST stop: no further 0x21 polls.  NO claim of an FW stop.
        stats.phase = "HOST_STOPPED"
        log("HOST-STOP: RX-Pump beendet; CAN-Controller bleibt gemaess Protokoll on-bus")
        rx_clean = wire._v020_finish_rx(
            dev, deliver=raw_record_deliver(stats, late=True))
        check("host_stop_peek_ack_empty", "bestaetigtes n=0", rx_clean, rx_clean)
        check("host_stop_late_records", 0, stats.late_records,
              stats.late_records == 0)
        if not rx_clean or stats.late_records:
            raise RuntimeError("OP21 Staging nicht leer oder späte Records nach Host-Stop")
        diag = parse_diag_reply(wire.send_op(dev, 0x46, b"\0"))
        log("DIAG final: %s" % diag)
        diag_ok = final_diag_ok(diag)
        check("D4_FW_completion_and_errors",
              "err=0 busoff=0 last_tx_rc=0 txerr=0 rxerr=0 overrun=0 tx=1 rx=50 state=4",
              diag, diag_ok)
        final_ident = ident_with_retries(dev, EXPECTED_IDENT)
        check("host_stop_final_ident", EXPECTED_IDENT, final_ident, True)
        final_config = active_config_value(dev)
        check("host_stop_usb_config", 1, final_config, final_config == 1)
        overall = all(row[3] for row in summary)
        check("A1_gesamt", "alle Checks GRUEN",
              "GRUEN" if overall else "ROT", overall)
        write_summary(artifact_dir / "a1_summary.csv", summary)
        if overall:
            log("A1 URTEIL: GRUEN — normaler Build, Config 1, D3/D4 und Host-Stop")
            return 0
        log("A1 URTEIL: ROT_IM_CAN_OP_SATZ — Final-Diag/Ident pruefen")
        return 1

    except Exception as exc:
        log("A1 ABBRUCH: %s" % exc)
        if runtime_started and dev is not None:
            try:
                if not wire._drain_in(dev):
                    raise RuntimeError("EP_IN vor Final-Ident nicht drainbar")
                dev._xlcan_desync = False
                ident_with_retries(dev, EXPECTED_IDENT, attempts=2)
            except Exception as ident_exc:
                log("Finaler Ident nach Abbruch ebenfalls fehlgeschlagen: %s" % ident_exc)
        check("A1_gesamt", "alle Checks GRUEN", "ROT: %s" % exc, False)
        write_summary(artifact_dir / "a1_summary.csv", summary)
        if stage == "IDENT":
            log("A1 URTEIL: ROT_INKL_IDENT — Widerspruch zu T2' pruefen")
        elif stage == "CAN":
            log("A1 URTEIL: ROT_IM_CAN_OP_SATZ — Config-2-Annahme analysieren")
        else:
            log("A1 URTEIL: ABBRUCH_VOR_RUNTIME_IDENT — Load/Setup pruefen")
        return 1
    finally:
        if dev is not None:
            usb.util.dispose_resources(dev)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", help="normal release firmware.bin (no probe flags)")
    parser.add_argument("--artifact-dir", default=str(
        REPO_ROOT / "artifacts/v0.20-peek-ack/a1"))
    parser.add_argument("--oracle-port", default="/dev/ttyUSB0")
    parser.add_argument("--oracle-script", default=str(
        REPO_ROOT / "kernel/xlcan/test/hardware/xlcan_oracle.py"))
    args = parser.parse_args(argv)
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
