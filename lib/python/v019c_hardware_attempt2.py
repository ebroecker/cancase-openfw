#!/usr/bin/env python3
"""Separate v0.19c attempt2 acceptance with semantic empty-ring gates.

Attempt1 remains formally ROT and is not modified. This new preregistered
version accepts an empty ring as used=0, head==tail and both indices in 0..15.
Every receive loop calls only bus.recv(); no private pump is implemented here.
A run requires a fresh power cycle, contact check, current script pins and a
15-minute confirmation nonce. The FW controller remains on-bus after close.
"""

import argparse
from collections import Counter
import csv
import datetime as dt
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import time

import can

import cancase_interface as ci

REPO_ROOT = Path(__file__).resolve().parents[2]
ARTIFACT_ROOT = REPO_ROOT / "artifacts/v0.19c-python-can-attempt2"
DEFAULT_ORACLE = REPO_ROOT / "kernel/xlcan/test/xlcan_oracle.py"
ORACLE_ID = 0x7A1
D4_SLCAN = "t1234DEADBEEF"
PIN_RELPATHS = (
    "lib/python/cancase_interface.py",
    "lib/python/v020_peek_ack.py",
    "lib/python/fwloader.py",
    "lib/python/v019c_hardware_attempt2.py",
    "lib/python/test_cancase_interface.py",
    "lib/python/test_v019c_hardware_attempt2.py",
    "lib/python/test_v020_peek_ack.py",
    "kernel/xlcan/test/xlcan_oracle.py",
    "docs/v0.19c-attempt2-preregistration.md",
)


def log(msg):
    print("[v0.19c %s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


class Tee:
    def __init__(self, *streams):
        self.streams = streams

    def write(self, data):
        for stream in self.streams:
            stream.write(data)

    def flush(self):
        for stream in self.streams:
            stream.flush()


def confirmation_path(artifact_dir):
    return artifact_dir.with_name(artifact_dir.name + "-confirmation.log")


def prepare_attempt_dir(artifact_dir):
    if artifact_dir.exists() and any(artifact_dir.iterdir()):
        raise RuntimeError("attempt directory is not empty: %s" % artifact_dir)
    artifact_dir.mkdir(parents=True, exist_ok=True)


def verify_prerequisites(args):
    artifact_dir = args.artifact_dir
    confirmation = confirmation_path(artifact_dir)
    fields = {}
    for line in confirmation.read_text().splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            fields[key] = value
    nonce = os.environ.get("V019C_CONFIRMATION_NONCE", "")
    if "V019C_STROMZYKLUS_BESTAETIGT" not in fields:
        raise RuntimeError("power-cycle confirmation missing")
    if fields.get("ORAKEL_BEREIT") != args.oracle_port:
        raise RuntimeError("oracle port confirmation mismatch")
    if not re.fullmatch(r"[0-9a-f]{32}", nonce) or fields.get("V019C_NONCE") != nonce:
        raise RuntimeError("confirmation nonce missing/mismatch")
    if fields.get("V019C_MODE") != args.mode or fields.get("V019C_ATTEMPT") != artifact_dir.name:
        raise RuntimeError("confirmation belongs to another run")
    pin_path = artifact_dir.parent.parent / "script-pins.txt"
    pin_hash = hashlib.sha256(pin_path.read_bytes()).hexdigest()
    if fields.get("V019C_PIN_SHA256") != pin_hash:
        raise RuntimeError("confirmation pin hash mismatch")
    image_md5 = hashlib.md5(args.image.read_bytes()).hexdigest()
    if fields.get("FW_MD5") != ci.EXPECTED_MD5 or image_md5 != ci.EXPECTED_MD5:
        raise RuntimeError("FW MD5 confirmation mismatch")
    timestamp = dt.datetime.strptime(
        fields["timestamp_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=dt.timezone.utc)
    age = (dt.datetime.now(dt.timezone.utc) - timestamp).total_seconds()
    if not 0 <= age <= 900:
        raise RuntimeError("confirmation is older than 15 minutes or in the future")
    listed = {}
    for line in pin_path.read_text().splitlines():
        if line.strip():
            digest, relpath = line.split(None, 1)
            listed[relpath.strip()] = digest
    for relpath in PIN_RELPATHS:
        actual = hashlib.sha256((REPO_ROOT / relpath).read_bytes()).hexdigest()
        if listed.get(relpath) != actual:
            raise RuntimeError("script pin mismatch: %s" % relpath)
    (artifact_dir / "script-pins.txt").write_bytes(pin_path.read_bytes())
    (artifact_dir / "user-confirmation.log").write_bytes(confirmation.read_bytes())
    return image_md5, pin_hash


def write_summary(path, rows):
    temporary = path.with_suffix(path.suffix + ".tmp")
    with temporary.open("w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(["check", "expected", "actual", "ok"])
        writer.writerows(rows)
    temporary.replace(path)


def write_manifest(artifact_dir):
    """Atomically pin every artifact except the manifest itself."""
    path = artifact_dir / "SHA256SUMS"
    temporary = path.with_suffix(path.suffix + ".tmp")
    files = sorted(item for item in artifact_dir.iterdir()
                   if item.is_file() and item.name not in (path.name, temporary.name))
    with temporary.open("w", encoding="utf-8") as handle:
        for item in files:
            digest = hashlib.sha256(item.read_bytes()).hexdigest()
            handle.write("%s  %s\n" % (digest, item.name))
        handle.flush()
        os.fsync(handle.fileno())
    temporary.replace(path)


def parse_oracle_verdict(text):
    match = re.search(
        r"ORAKEL-URTEIL: (GRUEN|ROT) \(Treffer=(\d+), erwartet 1; "
        r"Hintergrund=(\d+)\)", text)
    if not match:
        return None
    return {"verdict": match.group(1), "hits": int(match.group(2)),
            "background": int(match.group(3))}


class RxStats:
    def __init__(self, total):
        self.total = total
        self.counts = Counter()
        self.records = []
        self.order_errors = 0
        self.unexpected = 0
        self.phase = "D3"

    def add(self, msg):
        index = len(self.records)
        data = bytes(msg.data)
        seq = data[0] if data else None
        expected_seq = index % 256
        expected = (msg.arbitration_id == ORACLE_ID and
                    not msg.is_extended_id and not msg.is_remote_frame and
                    not msg.is_fd and msg.dlc == 8 and len(data) == 8 and
                    data[1:] == b"\xA5" * 7 and msg.channel == 0)
        order_ok = seq == expected_seq
        if not order_ok:
            self.order_errors += 1
        if not expected:
            self.unexpected += 1
        else:
            self.counts[seq] += 1
        self.records.append({
            "arrival_index": index,
            "phase": self.phase,
            "expected_seq": expected_seq,
            "seq": seq,
            "order_ok": int(order_ok),
            "expected_format": int(expected),
            "id": msg.arbitration_id,
            "dlc": msg.dlc,
            "data": data.hex().upper(),
            "timestamp": msg.timestamp,
        })

    def expected_counts(self):
        base, remainder = divmod(self.total, 256)
        return {seq: base + (1 if seq < remainder else 0) for seq in range(256)}

    def missing(self):
        expected = self.expected_counts()
        return sum(max(0, expected[seq] - self.counts[seq]) for seq in range(256))

    def duplicates(self):
        expected = self.expected_counts()
        return sum(max(0, self.counts[seq] - expected[seq]) for seq in range(256))

    def write_csv(self, path):
        fields = ["arrival_index", "phase", "expected_seq", "seq", "order_ok",
                  "expected_format", "id", "dlc", "data", "timestamp"]
        with path.open("w", newline="") as handle:
            writer = csv.DictWriter(handle, fieldnames=fields)
            writer.writeheader()
            writer.writerows(self.records)


def start_oracle(args, name, extra):
    path = args.artifact_dir / (name + ".log")
    handle = path.open("w")
    cmd = [sys.executable, str(args.oracle_script), "--port", args.oracle_port] + extra
    log("Orakel start: %s" % " ".join(cmd))
    proc = subprocess.Popen(cmd, stdout=handle, stderr=subprocess.STDOUT)
    return proc, handle, path


def recv_oracle(bus, proc, log_path, stats, *, timeout_s, tail_s, ready=None):
    started = time.monotonic()
    tail_deadline = None
    try:
        while True:
            now = time.monotonic()
            if now - started > timeout_s:
                raise RuntimeError("oracle/receive timeout after %.1f s" % timeout_s)
            if ready is not None:
                ready(now)
            msg = bus.recv(timeout=0.1)
            if msg is not None:
                stats.add(msg)
            rc = proc.poll()
            if rc is not None:
                if tail_deadline is None:
                    tail_deadline = now + tail_s
                elif now >= tail_deadline:
                    return rc
    finally:
        if proc.poll() is None:
            proc.kill()
        proc.wait()


def ring_empty(diag):
    head = diag["ring_head"]
    tail = diag["ring_tail"]
    return (diag["ring_used"] == 0 and head == tail and
            0 <= head < 16 and 0 <= tail < 16)


def baseline_ok(diag):
    return (diag["rx_count"] == 0 and diag["err"] == 0 and
            diag["busoff_count"] == 0 and diag["overrun_count"] == 0 and
            ring_empty(diag))


def final_ok(diag, *, rx, tx):
    return (diag["rx_count"] == rx and diag["tx_count"] == tx and
            diag["err"] == 0 and diag["busoff_count"] == 0 and
            diag["overrun_count"] == 0 and diag["fw_state"] == 4 and
            ring_empty(diag) and diag["txerr"] == 0 and
            diag["rxerr"] == 0 and
            (tx == 0 or diag["last_tx_rc"] == 0))


def open_bus(args):
    return can.Bus(interface="cancase", channel=0, bitrate=500000,
                   ignore_config=True, image=str(args.image),
                   poll_interval_s=0.002)


def run_d3d4(args, rows, stats):
    bus = None
    failure = None

    def check(name, expected, actual, ok):
        rows.append([name, expected, actual, int(bool(ok))])
        log("CHECK %-32s expected=%s actual=%s => %s" %
            (name, expected, actual, "GRUEN" if ok else "ROT"))
        return bool(ok)

    try:
        image_md5, pin_hash = verify_prerequisites(args)
        check("prerequisites", "pins/nonce/MD5", "%s/%s" % (image_md5, pin_hash), True)
        bus = open_bus(args)
        baseline = bus.read_diag()
        if not check("baseline_diag", "rx=0 err=0 ring leer(h=t,used=0)", baseline,
                     baseline_ok(baseline)):
            raise RuntimeError("baseline control ROT; D3 nicht gestartet")

        proc, handle, log_path = start_oracle(
            args, "d3_oracle", ["--send", "50", "--interval", "0.05"])
        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=60, tail_s=1.0)
        finally:
            handle.close()
        check("D3_oracle_rc", 0, rc, rc == 0)
        check("D3_total", 50, len(stats.records), len(stats.records) == 50)
        check("D3_missing", 0, stats.missing(), stats.missing() == 0)
        check("D3_duplicates", 0, stats.duplicates(), stats.duplicates() == 0)
        check("D3_order_errors", 0, stats.order_errors, stats.order_errors == 0)
        check("D3_unexpected", 0, stats.unexpected, stats.unexpected == 0)
        if not all(row[3] for row in rows):
            raise RuntimeError("D3 control ROT; D4 nicht gestartet")

        stats.phase = "D4"
        proc, handle, log_path = start_oracle(args, "d4_oracle", ["--expect", D4_SLCAN])
        tx_state = {"ready_at": None, "sent": False}

        def ready_and_send(now):
            if tx_state["sent"]:
                return
            if "Stick-Preflight GRUEN" not in log_path.read_text(errors="replace"):
                return
            if tx_state["ready_at"] is None:
                tx_state["ready_at"] = now
                log("D4 preflight green; TX in 1 s")
            if now - tx_state["ready_at"] >= 1.0:
                bus.send(can.Message(arbitration_id=0x123,
                                     data=b"\xDE\xAD\xBE\xEF", dlc=4,
                                     is_extended_id=False))
                tx_state["sent"] = True
                log("D4 op23 sent")

        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=60, tail_s=1.0,
                             ready=ready_and_send)
        finally:
            handle.close()
        verdict = parse_oracle_verdict(log_path.read_text(errors="replace"))
        check("D4_tx_sent", True, tx_state["sent"], tx_state["sent"])
        check("D4_oracle_rc", 0, rc, rc == 0)
        check("D4_verdict", "GRUEN/1/0", verdict,
              verdict == {"verdict": "GRUEN", "hits": 1, "background": 0})
    except Exception as exc:
        failure = exc
        log("D3D4 ABBRUCH: %s" % exc)
    finally:
        if bus is not None:
            try:
                bus.shutdown()
                check("close", "drain/diag/ident", "GRUEN", True)
                diag = bus.last_diag
                check("final_diag", "rx=50 tx=1 err=0 ring leer(h=t,used=0)", diag,
                      diag is not None and final_ok(diag, rx=50, tx=1))
                check("final_ident", ci.EXPECTED_IDENT, bus.last_ident,
                      bus.last_ident == ci.EXPECTED_IDENT)
                check("late_messages", 0, len(bus.late_messages),
                      len(bus.late_messages) == 0)
                check("transport_errors", 0, bus.stats["transport_errors"],
                      bus.stats["transport_errors"] == 0)
            except Exception as exc:
                failure = failure or exc
                check("close", "kein Fehler", str(exc), False)
    if failure is not None:
        rows.append(["run_abort", "kein Abbruch", str(failure), 0])
    stats.write_csv(args.artifact_dir / "records.csv")
    return failure is None


def run_soak(args, rows, stats):
    bus = None
    failure = None

    def check(name, expected, actual, ok):
        rows.append([name, expected, actual, int(bool(ok))])
        log("CHECK %-32s expected=%s actual=%s => %s" %
            (name, expected, actual, "GRUEN" if ok else "ROT"))
        return bool(ok)

    try:
        image_md5, pin_hash = verify_prerequisites(args)
        check("prerequisites", "pins/nonce/MD5", "%s/%s" % (image_md5, pin_hash), True)
        bus = open_bus(args)
        baseline = bus.read_diag()
        if not check("baseline_diag", "rx=0 err=0 ring leer(h=t,used=0)", baseline,
                     baseline_ok(baseline)):
            raise RuntimeError("baseline control ROT; Soak nicht gestartet")
        proc, handle, log_path = start_oracle(
            args, "soak_oracle", ["--send", "2000", "--interval", "0.005"])
        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=90, tail_s=2.0)
        finally:
            handle.close()
        check("oracle_rc", 0, rc, rc == 0)
        check("frame_total", 2000, len(stats.records), len(stats.records) == 2000)
        check("frame_missing", 0, stats.missing(), stats.missing() == 0)
        check("frame_duplicates", 0, stats.duplicates(), stats.duplicates() == 0)
        check("order_errors", 0, stats.order_errors, stats.order_errors == 0)
        check("unexpected", 0, stats.unexpected, stats.unexpected == 0)
        log("timeout_events=%d (separate, idempotent)" %
            bus.stats["timeout_events"])
        rows.append(["timeout_events_report", "Messwert",
                     bus.stats["timeout_events"], 1])
    except Exception as exc:
        failure = exc
        log("SOAK ABBRUCH: %s" % exc)
    finally:
        if bus is not None:
            try:
                bus.shutdown()
                check("close", "drain/diag/ident", "GRUEN", True)
                diag = bus.last_diag
                check("final_diag", "rx=2000 tx=0 err=0 ring leer(h=t,used=0)", diag,
                      diag is not None and final_ok(diag, rx=2000, tx=0))
                check("final_ident", ci.EXPECTED_IDENT, bus.last_ident,
                      bus.last_ident == ci.EXPECTED_IDENT)
                check("late_messages", 0, len(bus.late_messages),
                      len(bus.late_messages) == 0)
                check("transport_errors", 0, bus.stats["transport_errors"],
                      bus.stats["transport_errors"] == 0)
            except Exception as exc:
                failure = failure or exc
                check("close", "kein Fehler", str(exc), False)
    if failure is not None:
        rows.append(["run_abort", "kein Abbruch", str(failure), 0])
    stats.write_csv(args.artifact_dir / "records.csv")
    return failure is None


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="mode", required=True)
    for mode in ("d3d4", "soak"):
        child = sub.add_parser(mode)
        child.add_argument("--artifact-dir", type=Path)
        child.add_argument("--image", type=Path, default=ci.DEFAULT_IMAGE)
        child.add_argument("--oracle-port", default="/dev/ttyUSB0")
        child.add_argument("--oracle-script", type=Path, default=DEFAULT_ORACLE)
    args = parser.parse_args(argv)
    args.image = args.image.resolve()
    args.oracle_script = args.oracle_script.resolve()
    if args.artifact_dir is None:
        args.artifact_dir = ARTIFACT_ROOT / args.mode / "attempt2"
    args.artifact_dir = args.artifact_dir.resolve()
    return args


def main(argv=None):
    args = parse_args(argv)
    prepare_attempt_dir(args.artifact_dir)
    total = 50 if args.mode == "d3d4" else 2000
    stats = RxStats(total)
    rows = []
    host_path = args.artifact_dir / "host.log"
    host = host_path.open("x", encoding="utf-8")
    old_stdout, old_stderr = sys.stdout, sys.stderr
    sys.stdout = Tee(old_stdout, host)
    sys.stderr = Tee(old_stderr, host)
    close_error = None
    try:
        ok = run_d3d4(args, rows, stats) if args.mode == "d3d4" else run_soak(args, rows, stats)
    except Exception as exc:
        ok = False
        rows.append(["runner_abort", "kein Abbruch", str(exc), 0])
        log("RUNNER ABBRUCH: %s" % exc)
    try:
        sys.stdout.flush()
        sys.stderr.flush()
        host.flush()
        os.fsync(host.fileno())
    except Exception as exc:
        close_error = exc
        ok = False
    finally:
        sys.stdout, sys.stderr = old_stdout, old_stderr
    try:
        host.close()
    except Exception as exc:
        close_error = close_error or exc
        ok = False
    rows.append(["host_log_close", "fehlerfrei", str(close_error or "ok"),
                 int(close_error is None)])
    ok = ok and all(row[3] for row in rows)
    summary_path = args.artifact_dir / "summary.csv"
    write_summary(summary_path, rows)
    verdict = "GRUEN" if ok else "ROT"
    status_path = args.artifact_dir / "run-status.txt"
    status_path.write_text(
        "verdict=%s\nmode=%s\nimage_md5=%s\n" %
        (verdict, args.mode, hashlib.md5(args.image.read_bytes()).hexdigest()))
    try:
        write_manifest(args.artifact_dir)
    except Exception as exc:
        ok = False
        verdict = "ROT"
        rows.append(["artifact_manifest", "vollständig", str(exc), 0])
        write_summary(summary_path, rows)
        status_path.write_text(
            "verdict=ROT\nmode=%s\nimage_md5=%s\n" %
            (args.mode, hashlib.md5(args.image.read_bytes()).hexdigest()))
        try:
            write_manifest(args.artifact_dir)
        except Exception:
            pass
        log("ARTEFAKT-MANIFEST FEHLER: %s" % exc)
    print("V019C URTEIL: %s (%s, %s)" % (verdict, args.mode, summary_path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
