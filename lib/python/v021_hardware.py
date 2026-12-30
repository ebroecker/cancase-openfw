#!/usr/bin/env python3
"""Preregistered openfw v0.21 LED + transport hardware acceptance.

D3/D4 and 2000-frame soak retain the transport gates and add interactive,
logged visual RX/TX/ERR checks. err-auto uses an intentional 500k/1M mismatch
and requires both visual ERR evidence and nonzero FW error counters.
Every receive loop calls only bus.recv().
A run requires fresh power cycle, contact check, current script pins, a
15-minute confirmation nonce and visual answers during the run. The FW
controller remains on-bus after close.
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
ARTIFACT_ROOT = REPO_ROOT / "artifacts/v0.21-led"
DEFAULT_ORACLE = REPO_ROOT / "kernel/xlcan/test/hardware/xlcan_oracle.py"
ORACLE_ID = 0x7A1
D4_SLCAN = "t1234DEADBEEF"
PIN_RELPATHS = (
    "lib/python/cancase_interface.py",
    "lib/python/v020_peek_ack.py",
    "lib/python/fwloader.py",
    "lib/python/v021_hardware.py",
    "tests/production/test_cancase_interface.py",
    "tests/hardware/test_v021_hardware.py",
    "tests/production/test_v020_peek_ack.py",
    "kernel/xlcan/test/hardware/xlcan_oracle.py",
    "docs/v0.21-normal-led-preregistration.md",
)


def log(msg):
    print("[v0.21 %s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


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
    nonce = os.environ.get("V021_CONFIRMATION_NONCE", "")
    if "V021_STROMZYKLUS_BESTAETIGT" not in fields:
        raise RuntimeError("power-cycle confirmation missing")
    if fields.get("ORAKEL_BEREIT") != args.oracle_port:
        raise RuntimeError("oracle port confirmation mismatch")
    if not re.fullmatch(r"[0-9a-f]{32}", nonce) or fields.get("V021_NONCE") != nonce:
        raise RuntimeError("confirmation nonce missing/mismatch")
    if fields.get("V021_MODE") != args.mode or fields.get("V021_ATTEMPT") != artifact_dir.name:
        raise RuntimeError("confirmation belongs to another run")
    pin_path = artifact_dir.parent.parent / "script-pins.txt"
    pin_hash = hashlib.sha256(pin_path.read_bytes()).hexdigest()
    if fields.get("V021_PIN_SHA256") != pin_hash:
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


def visual_log(artifact_dir, field, text):
    clean = " ".join(str(text).splitlines())
    line = "%s=%s" % (field, clean)
    print("VISUAL " + line, flush=True)
    with (artifact_dir / "visual-confirmation.log").open("a", encoding="utf-8") as handle:
        handle.write(line + "\n")
        handle.flush()
        os.fsync(handle.fileno())


def visual_note(artifact_dir, field, text):
    visual_log(artifact_dir, field, "INFO # " + text)


def visual_arm(artifact_dir, field, text):
    print(text + " [nur Enter]", flush=True)
    answer = sys.stdin.readline()
    if answer == "":
        raise RuntimeError("visual arm EOF: " + field)
    if answer not in ("\n", "\r\n"):
        raise RuntimeError("visual arm requires Enter: " + field)
    visual_log(artifact_dir, field, "ENTER")


def visual_ask(artifact_dir, field, question):
    print(question + " [ja/nein/unbeobachtet] ", flush=True)
    answer = sys.stdin.readline().strip().lower()
    if answer in ("y", "ja", "yes"):
        result, logged = True, "ja"
    elif answer in ("n", "nein", "no"):
        result, logged = False, "nein"
    else:
        result, logged = None, answer or "ungueltig"
    visual_log(artifact_dir, field, logged + " # " + question)
    return result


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


def err_baseline_ok(diag):
    """Strict fresh/no-prior-TX baseline for the intentional ERR run."""
    return bool(diag is not None and baseline_ok(diag) and
                diag["tx_count"] == 0 and diag["txerr"] == 0 and
                diag["rxerr"] == 0 and diag["fw_state"] == 4 and
                diag["last_tx_rc"] == -1000)


def diag_error_evidence(diag, baseline):
    """Objective post-minus-baseline delta for the intentional ERR run."""
    fields = ("err", "busoff_count", "txerr", "rxerr")
    return bool(diag is not None and baseline is not None and
                any(diag[field] != baseline[field] for field in fields))


def diag_no_dut_tx(diag):
    return bool(diag is not None and diag["tx_count"] == 0 and
                diag["last_tx_rc"] == -1000 and diag["fw_state"] == 4)


def diag_error_safe(diag):
    """Reject passive/bus-off or counters at/above the passive threshold."""
    return bool(diag is not None and diag["err"] == 0 and
                diag["busoff_count"] == 0 and
                diag["txerr"] < 128 and diag["rxerr"] < 128)


def diag_err_final_ok(diag):
    return bool(diag_error_safe(diag) and diag_no_dut_tx(diag) and
                ring_empty(diag))


def open_bus(args):
    return can.Bus(interface="cancase", channel=0, bitrate=500000,
                   ignore_config=True, image=str(args.image),
                   poll_interval_s=0.002)


def run_d3d4(args, rows, stats):
    bus = None
    failure = None
    final_rx = 0
    final_tx = 0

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
        baseline_dark = visual_ask(
            args.artifact_dir, "BASELINE_LEDS_DUNKEL",
            "Sind RX-, TX- und ERR-LED CH0 vor D3/D4 dunkel?")
        if not check("visual_baseline_dark", "alle dunkel", baseline_dark, baseline_dark):
            raise RuntimeError("visuelle Baseline ROT/unbeobachtet; D3 nicht gestartet")

        visual_note(args.artifact_dir, "D3_WATCH",
                    "Gleich RX-LED CH0 und ERR-LED waehrend 50 Frames beobachten.")
        visual_arm(args.artifact_dir, "D3_READY",
                   "Beobachtung bereit? Enter startet D3; danach bitte nicht wegsehen.")
        proc, handle, log_path = start_oracle(
            args, "d3_oracle", ["--send", "50", "--interval", "0.05"])
        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=60, tail_s=1.0)
        finally:
            handle.close()
        final_rx = 50
        check("D3_oracle_rc", 0, rc, rc == 0)
        check("D3_total", 50, len(stats.records), len(stats.records) == 50)
        check("D3_missing", 0, stats.missing(), stats.missing() == 0)
        check("D3_duplicates", 0, stats.duplicates(), stats.duplicates() == 0)
        check("D3_order_errors", 0, stats.order_errors, stats.order_errors == 0)
        check("D3_unexpected", 0, stats.unexpected, stats.unexpected == 0)
        visual_rx = visual_ask(args.artifact_dir, "D3_RX_SICHTBAR",
                               "War die RX-LED CH0 waehrend des D3-Fensters sichtbar aktiv?")
        check("visual_D3_RX", "sichtbar aktiv", visual_rx, visual_rx)
        visual_err_dark = visual_ask(args.artifact_dir, "D3_ERR_DUNKEL",
                                     "War die ERR-LED waehrend D3 dunkel?")
        check("visual_D3_ERR_DARK", "dunkel", visual_err_dark, visual_err_dark)
        if not all(row[3] for row in rows):
            raise RuntimeError("D3 control ROT; D4 nicht gestartet")

        stats.phase = "D4"
        visual_note(args.artifact_dir, "D4_WATCH",
                    "Ab jetzt TX-LED CH0 beobachten; nach Orakel-Preflight GRUEN "
                    "sendet der Runner automatisch in 1 s genau einen Frame.")
        visual_arm(args.artifact_dir, "D4_ARMED",
                   "Beobachtung bereit? Enter startet D4; bitte bis zum TX weiter schauen.")
        proc, handle, log_path = start_oracle(
            args, "d4_oracle", ["--listen", "5", "--expect", D4_SLCAN])
        tx_state = {"ready_at": None, "sent": False}

        def ready_and_send(now):
            nonlocal final_tx
            if tx_state["sent"]:
                return
            text = log_path.read_text(errors="replace")
            if "Listen " not in text or "erwarte 1x" not in text:
                return
            if tx_state["ready_at"] is None:
                tx_state["ready_at"] = now
                log("D4 listen window active; TX in 1 s")
            if now - tx_state["ready_at"] >= 1.0:
                if proc.poll() is not None:
                    raise RuntimeError("D4 oracle exited before TX; kein Send")
                bus.send(can.Message(arbitration_id=0x123,
                                     data=b"\xDE\xAD\xBE\xEF", dlc=4,
                                     is_extended_id=False))
                final_tx = 1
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
        visual_tx = visual_ask(args.artifact_dir, "D4_TX_SICHTBAR",
                               "Hat die TX-LED CH0 beim einzelnen D4-Frame sichtbar geblinkt?")
        check("visual_D4_TX", "sichtbar geblinkt", visual_tx, visual_tx)
    except Exception as exc:
        failure = exc
        log("D3D4 ABBRUCH: %s" % exc)
    finally:
        if bus is not None:
            try:
                bus.shutdown()
                check("close", "drain/diag/ident", "GRUEN", True)
                diag = bus.last_diag
                expected = "rx=%d tx=%d err=0 ring leer(h=t,used=0)" % (final_rx, final_tx)
                check("final_diag", expected, diag,
                      diag is not None and final_ok(diag, rx=final_rx, tx=final_tx))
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
    return failure is None and all(row[3] for row in rows)


def run_err(args, rows, stats):
    """Intentional 500k/1M mismatch with strict baseline/final safety gates."""
    bus = None
    baseline = None
    failure = None
    mismatch_started = False
    restore_attempted = False
    stats.phase = "ERR"

    def check(name, expected, actual, ok):
        rows.append([name, expected, actual, int(bool(ok))])
        log("CHECK %-32s expected=%s actual=%s => %s" %
            (name, expected, actual, "GRUEN" if ok else "ROT"))
        return bool(ok)

    def restore_oracle():
        nonlocal restore_attempted
        if restore_attempted:
            return
        restore_attempted = True
        stats.phase = "ERR_CLEANUP"
        rc = None
        error = None
        try:
            proc, handle, log_path = start_oracle(
                args, "err_restore_oracle", ["--scode", "S6", "--listen", "0.2"])
            try:
                rc = recv_oracle(bus, proc, log_path, stats,
                                 timeout_s=30, tail_s=1.0)
            finally:
                handle.close()
        except Exception as exc:
            error = exc
        ok = error is None and rc == 0
        check("ERR_oracle_restore", "S6-Preflight + 0.2 s Listen, fehlerfrei rc=0",
              error or rc, ok)
        stats.phase = "ERR"
        return ok

    try:
        image_md5, pin_hash = verify_prerequisites(args)
        check("prerequisites", "pins/nonce/MD5", "%s/%s" % (image_md5, pin_hash), True)
        bus = open_bus(args)
        baseline = bus.read_diag()
        if not check("baseline_diag", "frisch: rx/tx=0 TEC/REC=0 state=4 ring leer",
                     baseline, err_baseline_ok(baseline)):
            raise RuntimeError("strenge ERR-Baseline ROT; Mismatch nicht gestartet")
        baseline_dark = visual_ask(
            args.artifact_dir, "BASELINE_LEDS_DUNKEL",
            "Sind RX-, TX- und ERR-LED CH0 vor dem ERR-Experiment dunkel?")
        if not check("visual_baseline_dark", "alle dunkel", baseline_dark, baseline_dark):
            raise RuntimeError("visuelle Baseline ROT/unbeobachtet; ERR nicht gestartet")

        visual_note(args.artifact_dir, "ERR_WATCH",
                    "ABSZICHTLICHER Busfehler: DUT 500k, ein Orakel-TX-Kommando "
                    "mit 1M; Controller-Retransmission ist moeglich. ERR-LED CH0 "
                    "waehrend und 1 s danach beobachten. Passive/Bus-off in Post-/Final-"
                    "Snapshots = ROT; transiente Zustaende sind nicht ausgeschlossen. "
                    "Anschliessend automatischer S6-Restore, danach Stromzyklus beider Sticks.")
        visual_arm(args.artifact_dir, "ERR_READY",
                   "Risiko gelesen und Beobachtung bereit? Enter startet genau ein S8-TX-Kommando.")
        proc, handle, log_path = start_oracle(
            args, "err_oracle", ["--scode", "S8", "--send", "1"])
        mismatch_started = True
        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=60, tail_s=1.0)
        finally:
            handle.close()
        check("ERR_oracle_rc", 0, rc, rc == 0)
        if not restore_oracle():
            raise RuntimeError("S6-Restore fehlgeschlagen; Beweispfad abgebrochen")
        visual_err = visual_ask(
            args.artifact_dir, "ERR_SICHTBAR",
            "Hat die ERR-LED CH0 beim absichtlichen Bitrate-Mismatch sichtbar geleuchtet?")
        check("visual_ERR", "sichtbar geleuchtet", visual_err, visual_err)
        diag = bus.read_diag()
        check("ERR_diag_evidence", "err/busoff/txerr/rxerr Delta zur Null-Baseline",
              diag, diag_error_evidence(diag, baseline))
        check("ERR_safety", "Post: err=0 busoff=0 TEC/REC<128", diag,
              diag_error_safe(diag))
        check("ERR_no_dut_tx", "Post: tx=0 last_tx_rc=-1000 state=4", diag,
              diag_no_dut_tx(diag))
        rows.append(["ERR_received_records_report", "Messwert, kein Frame-Gate",
                     len(stats.records), 1])
    except Exception as exc:
        failure = exc
        log("ERR ABBRUCH: %s" % exc)
    finally:
        if mismatch_started:
            restore_oracle()
        if bus is not None:
            try:
                bus.shutdown()
                check("close", "Transport/Ident trotz absichtlichem CAN-Fehler", "GRUEN", True)
                diag = bus.last_diag
                check("final_diag", "Final: sicher, kein DUT-TX, state=4, Ring leer",
                      diag, diag_err_final_ok(diag))
                check("final_ident", ci.EXPECTED_IDENT, bus.last_ident,
                      bus.last_ident == ci.EXPECTED_IDENT)
                rows.append(["late_messages_report", "Messwert, kein Frame-Gate",
                             len(bus.late_messages), 1])
                check("transport_errors", 0, bus.stats["transport_errors"],
                      bus.stats["transport_errors"] == 0)
                rows.append(["timeout_events_report", "Messwert",
                             bus.stats["timeout_events"], 1])
            except Exception as exc:
                failure = failure or exc
                check("close", "kein Fehler", str(exc), False)
        if mismatch_started:
            try:
                visual_arm(args.artifact_dir, "ERR_CLEANUP",
                           "Beide Sticks jetzt physisch stromlos gemacht und neu gestartet? "
                           "Nur Enter bestaetigt den durchgeführten Stromzyklus.")
                rows.append(["ERR_cleanup", "beider Sticks Stromzyklus bestaetigt", "ENTER", 1])
            except Exception as exc:
                failure = failure or exc
                check("ERR_cleanup", "beider Sticks Stromzyklus bestaetigt", str(exc), False)
    if failure is not None:
        rows.append(["run_abort", "kein Abbruch", str(failure), 0])
    stats.write_csv(args.artifact_dir / "records.csv")
    return failure is None and all(row[3] for row in rows)


def run_soak(args, rows, stats):
    bus = None
    failure = None
    final_rx = 0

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
        baseline_dark = visual_ask(
            args.artifact_dir, "BASELINE_LEDS_DUNKEL",
            "Sind RX-, TX- und ERR-LED CH0 vor dem Soak dunkel?")
        if not check("visual_baseline_dark", "alle dunkel", baseline_dark, baseline_dark):
            raise RuntimeError("visuelle Baseline ROT/unbeobachtet; Soak nicht gestartet")
        visual_note(args.artifact_dir, "SOAK_WATCH",
                    "Gleich RX-LED CH0 und ERR-LED waehrend 2000 Frames beobachten.")
        visual_arm(args.artifact_dir, "SOAK_READY",
                   "Beobachtung bereit? Enter startet den Soak; danach bitte nicht wegsehen.")
        proc, handle, log_path = start_oracle(
            args, "soak_oracle", ["--send", "2000", "--interval", "0.005"])
        try:
            rc = recv_oracle(bus, proc, log_path, stats, timeout_s=90, tail_s=2.0)
        finally:
            handle.close()
        final_rx = 2000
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
        visual_rx = visual_ask(args.artifact_dir, "SOAK_RX_SICHTBAR",
                               "War die RX-LED CH0 waehrend des Soak-Fensters sichtbar aktiv?")
        check("visual_SOAK_RX", "sichtbar aktiv", visual_rx, visual_rx)
        visual_err_dark = visual_ask(args.artifact_dir, "SOAK_ERR_DUNKEL",
                                     "War die ERR-LED waehrend des Soaks dunkel?")
        check("visual_SOAK_ERR_DARK", "dunkel", visual_err_dark, visual_err_dark)
    except Exception as exc:
        failure = exc
        log("SOAK ABBRUCH: %s" % exc)
    finally:
        if bus is not None:
            try:
                bus.shutdown()
                check("close", "drain/diag/ident", "GRUEN", True)
                diag = bus.last_diag
                expected = "rx=%d tx=0 err=0 ring leer(h=t,used=0)" % final_rx
                check("final_diag", expected, diag,
                      diag is not None and final_ok(diag, rx=final_rx, tx=0))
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
    return failure is None and all(row[3] for row in rows)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="mode", required=True)
    for mode in ("d3d4", "soak", "err-auto"):
        child = sub.add_parser(mode)
        child.add_argument("--artifact-dir", type=Path)
        child.add_argument("--image", type=Path, default=ci.DEFAULT_IMAGE)
        child.add_argument("--oracle-port", default="/dev/ttyUSB0")
        child.add_argument("--oracle-script", type=Path, default=DEFAULT_ORACLE)
    args = parser.parse_args(argv)
    args.image = args.image.resolve()
    args.oracle_script = args.oracle_script.resolve()
    if args.artifact_dir is None:
        args.artifact_dir = ARTIFACT_ROOT / args.mode / "attempt1"
    args.artifact_dir = args.artifact_dir.resolve()
    return args


def main(argv=None):
    args = parse_args(argv)
    prepare_attempt_dir(args.artifact_dir)
    total = {"d3d4": 50, "soak": 2000, "err-auto": 0}[args.mode]
    stats = RxStats(total)
    rows = []
    host_path = args.artifact_dir / "host.log"
    host = host_path.open("x", encoding="utf-8")
    old_stdout, old_stderr = sys.stdout, sys.stderr
    sys.stdout = Tee(old_stdout, host)
    sys.stderr = Tee(old_stderr, host)
    close_error = None
    try:
        runners = {"d3d4": run_d3d4, "soak": run_soak, "err-auto": run_err}
        ok = runners[args.mode](args, rows, stats)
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
    print("V021 URTEIL: %s (%s, %s)" % (verdict, args.mode, summary_path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
