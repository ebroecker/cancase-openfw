#!/usr/bin/env python3
"""v0.20 Linux Soak: 12000 frames with OP21 Peek+ACK.

Userspace Config-1 load, separated idle/timeout/transport counters, four-poll
drain rounds, fixed two-second tail, physical RX order and baseline/final diag.
Pure got=0 timeouts after bounded retry are idempotent and reported separately;
USB/format/ID/partial failures remain transport_errors and make the run ROT.
"""
import argparse
import csv
import datetime as dt
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from collections import Counter
from pathlib import Path

import usb.core
import usb.util

import v020_config1 as a1

REPO_ROOT = Path(__file__).resolve().parents[2]
TOTAL_FRAMES = 12000
EXPECTED_IDENT = "openfw cancase-openfw v0.20"
# Reproduzierbarer v0.20-Release-Build: 35480 B.
EXPECTED_MD5 = "3e9f3083f6ceee23dbf3e1e79834561c"
ORACLE_PORT = "/dev/ttyUSB0"
ORACLE_SCRIPT_REL = "kernel/xlcan/test/xlcan_oracle.py"
PIN_RELPATHS = (
    "lib/python/v020_linux_soak.py",
    "lib/python/v020_config1.py",
    "lib/python/v020_peek_ack.py",
    "lib/python/fwloader.py",
    "lib/python/test_v020_linux_soak.py",
    "lib/python/test_v020_config1.py",
    "lib/python/test_v020_peek_ack.py",
    "kernel/xlcan/test/xlcan_probe.py",
    "kernel/xlcan/test/test_xlcan_v020_probe.py",
    ORACLE_SCRIPT_REL,
    "docs/v0.20-preregistration.md",
)
ORACLE_INTERVAL = 0.005
TAIL_SECONDS = 2.0
MAX_POLLS_PER_ROUND = 4
RX_BATCH_FULL = 16
PREFLIGHT = "PREFLIGHT"
ACTIVE = "ACTIVE"
TAIL = "TAIL"
DEFAULT_ARTIFACT_DIR = (REPO_ROOT / "artifacts/v0.20-peek-ack" /
                        "linux-soak/attempt1")
TX_RE = re.compile(r"^\[(\d{2}:\d{2}:\d{2})\] TX (\d+):", re.M)


def log(msg):
    print("[T3 %s] %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def monotonic_ms(started):
    return (time.monotonic() - started) * 1000.0


def preflight_before_first_tx(text):
    preflight = text.find("Stick-Preflight GRUEN")
    first_tx = re.search(r"^\[\d{2}:\d{2}:\d{2}\] TX 001:", text, re.M)
    return (preflight >= 0 and first_tx is not None and
            preflight < first_tx.start())


def parse_oracle_timing(text, expected_frames=TOTAL_FRAMES,
                        expected_interval=ORACLE_INTERVAL):
    matches = list(TX_RE.finditer(text))
    times = [dt.datetime.strptime(match.group(1), "%H:%M:%S")
             for match in matches]
    sequences = [int(match.group(2)) for match in matches]
    sequence_ok = sequences == list(range(1, expected_frames + 1))
    completions = list(re.finditer(
        r"Senden fertig: (\d+) Frames auf 0x[0-9A-Fa-f]+, "
        r"Intervall ([0-9.]+) s", text))
    completion = completions[0] if len(completions) == 1 else None
    interval = float(completion.group(2)) if completion else None
    completed = bool(completion and matches and
                     int(completion.group(1)) == expected_frames and
                     interval == expected_interval and
                     completion.start() > matches[-1].end())
    elapsed = 0.0
    timestamp_order_ok = True
    for previous, current in zip(times, times[1:]):
        delta = (current - previous).total_seconds()
        if delta < 0:
            if previous.hour == 23 and current.hour == 0:
                delta += 24 * 60 * 60
            else:
                timestamp_order_ok = False
                break
        elapsed += delta
    minimum = max(0.0, (expected_frames - 1) * expected_interval - 1.0)
    elapsed_ok = timestamp_order_ok and elapsed + 1e-9 >= minimum
    return {
        "tx_frames": len(matches),
        "sequence_ok": sequence_ok,
        "interval": interval,
        "completed": completed,
        "completion_count": len(completions),
        "elapsed_s": elapsed,
        "minimum_s": minimum,
        "timestamp_order_ok": timestamp_order_ok,
        "elapsed_ok": elapsed_ok,
        "ok": (len(matches) == expected_frames and sequence_ok and
               completed and elapsed_ok),
    }


class DiagError(RuntimeError):
    def __init__(self, message, evidence):
        super().__init__(message)
        self.evidence = evidence


def diag_evidence(dev, reply=None, error=None):
    return {
        "raw_hex": reply.hex() if isinstance(reply, (bytes, bytearray)) else None,
        "got": getattr(dev, "_xlcan_last_got", 0),
        "reply_op": getattr(dev, "_xlcan_last_reply_op", None),
        "reply_len": getattr(dev, "_xlcan_last_reply_len", None),
        "read_timeout": getattr(dev, "_xlcan_last_read_timeout", False),
        "write_error": str(getattr(dev, "_xlcan_last_write_error", None)),
        "ring_head": (reply[32] if isinstance(reply, (bytes, bytearray)) and
                      len(reply) > 32 else None),
        "ring_tail": (reply[33] if isinstance(reply, (bytes, bytearray)) and
                      len(reply) > 33 else None),
        "ring_used": (reply[34] if isinstance(reply, (bytes, bytearray)) and
                      len(reply) > 34 else None),
        "error": str(error) if error is not None else None,
    }


def read_diag(dev):
    try:
        reply = a1.wire.send_op(dev, 0x46, b"\0")
        parsed = a1.parse_diag_reply(reply)
    except Exception as exc:
        raise DiagError(str(exc), diag_evidence(dev, locals().get("reply"), exc))
    parsed.update({
        "raw_hex": reply.hex(),
        "ring_head": reply[32],
        "ring_tail": reply[33],
        "ring_used": reply[34],
    })
    return parsed


def baseline_diag_ok(diag):
    return (diag["rx_count"] == 0 and diag["err"] == 0 and
            diag["busoff_count"] == 0 and diag["overrun_count"] == 0)


def final_diag_ok(diag):
    return (diag["rx_count"] == TOTAL_FRAMES and diag["err"] == 0 and
            diag["busoff_count"] == 0 and diag["overrun_count"] == 0 and
            diag["fw_state"] == 4 and diag["ring_head"] == 0 and
            diag["ring_tail"] == 0 and diag["ring_used"] == 0)


class T3Stats:
    def __init__(self, total=TOTAL_FRAMES):
        self.total = total
        self.polls = 0
        self.drain_rounds = 0
        self.idle_polls = 0
        self.empty_replies = 0
        self.transport_errors = 0
        self.timeout_events = 0
        self.desync_events = 0
        self.unexpected_frames = 0
        self.preflight_records = 0
        self.order_errors = 0
        self.counts = Counter()
        self.phase_polls = Counter()
        self.records = []
        self.all_records = []
        self.poll_rows = []
        self.error_rows = []
        self.order_error_examples = []
        self.unexpected_examples = []

    @property
    def received(self):
        return len(self.records)

    def expected_counts(self):
        base, remainder = divmod(self.total, 256)
        return {seq: base + (1 if seq < remainder else 0)
                for seq in range(256)}

    def missing_records(self):
        expected = self.expected_counts()
        return sum(max(0, expected[seq] - self.counts[seq])
                   for seq in range(256))

    def duplicate_records(self):
        expected = self.expected_counts()
        return sum(max(0, self.counts[seq] - expected[seq])
                   for seq in range(256))

    def count_mismatches(self):
        expected = self.expected_counts()
        return {seq: {"expected": expected[seq], "actual": self.counts[seq]}
                for seq in range(256) if self.counts[seq] != expected[seq]}

    def add_record(self, rec, phase, timestamp_ms):
        data = rec["data"]
        expected = (rec["ch"] == 0 and rec["ext"] == 0 and
                    rec["rtr"] == 0 and rec["id"] == a1.ORACLE_ID and
                    rec["dlc"] == 8 and len(data) == 8 and
                    data[1:] == b"\xA5" * 7)
        arrival_index = len(self.all_records)
        expected_index = self.received
        expected_seq = arrival_index % 256
        seq = data[0] if data else None
        # Die physische Order-Evidence gilt fuer JEDEN Record, auch fuer
        # unerwartete. Deren zusaetzliches Unexpected-Gate bleibt separat ROT.
        order_ok = seq == expected_seq
        row = {
            "arrival_index": arrival_index,
            "expected_index": expected_index,
            "record_kind": "expected" if expected else "unexpected",
            "phase": phase,
            "monotonic_ms": "%.3f" % timestamp_ms,
            "ltick": rec["tick"],
            "seq": seq,
            "expected_seq": expected_seq,
            "order_ok": int(order_ok),
            "ch": rec["ch"],
            "id": rec["id"],
            "dlc": rec["dlc"],
            "data": data.hex().upper(),
        }
        self.all_records.append(row)
        if not order_ok:
            self.order_errors += 1
            if len(self.order_error_examples) < 20:
                self.order_error_examples.append({
                    "arrival_index": arrival_index,
                    "expected_index": expected_index,
                    "expected_seq": expected_seq,
                    "actual_seq": seq,
                    "phase": phase,
                    "timestamp_ms": timestamp_ms,
                })
        if not expected:
            self.unexpected_frames += 1
            if len(self.unexpected_examples) < 20:
                self.unexpected_examples.append(rec)
            return
        if phase == PREFLIGHT:
            self.preflight_records += 1
        self.counts[seq] += 1
        self.records.append(row)

    def finalize_error_rows(self):
        for row in self.error_rows:
            index = row["arrival_index_at_error"]
            next_record = next((record for record in self.all_records
                                if record["arrival_index"] >= index), None)
            row["next_received_seq"] = (next_record["seq"]
                                        if next_record else None)
            row["next_received_monotonic_ms"] = (next_record["monotonic_ms"]
                                                 if next_record else None)
            row["next_received_arrival_index"] = (next_record["arrival_index"]
                                                  if next_record else None)

    def frame_gate_ok(self):
        return (self.received == self.total and self.order_errors == 0 and
                self.missing_records() == 0 and self.duplicate_records() == 0 and
                self.unexpected_frames == 0 and self.preflight_records == 0)


class T3Pump:
    def __init__(self, dev, stats, started):
        self.dev = dev
        self.stats = stats
        self.started = started
        self.idle_backoff = 0.001
        self.consecutive_errors = 0

    def _mark_desync(self):
        if not getattr(self.dev, "_xlcan_desync", False):
            self.stats.desync_events += 1
        self.dev._xlcan_desync = True

    def poll_once(self, phase):
        stats = self.stats
        stats.polls += 1
        stats.phase_polls[phase] += 1
        poll_index = stats.polls
        started_ms = monotonic_ms(self.started)
        before_seq = (stats.all_records[-1]["seq"]
                      if stats.all_records else None)
        before_idle = stats.idle_polls
        before_errors = stats.transport_errors
        before_timeouts = stats.timeout_events
        kind = "ERROR"
        records = []
        message = ""
        try:
            reply = a1.wire.send_op(self.dev, 0x21, read_timeout_ms=30)
        except usb.core.USBError as exc:
            self._mark_desync()
            stats.transport_errors += 1
            message = "USBError errno=%r backend=%r: %s" % (
                getattr(exc, "errno", None),
                getattr(exc, "backend_error_code", None), exc)
            reply = None
        else:
            read_timeout = getattr(self.dev, "_xlcan_last_read_timeout", False)
            got = getattr(self.dev, "_xlcan_last_got", 0)
            write_error = getattr(self.dev, "_xlcan_last_write_error", None)
            if (reply is None and read_timeout and got == 0 and
                    write_error is None and
                    getattr(self.dev, "_xlcan_last_error", None) is None):
                # Peek+ACK hat bounded mit frischen IDs wiederholt. Nichts
                # wurde ACK't; ein spaeter Reply wird vor dem naechsten Op
                # gequarantennt. Das ist kein transport_error.
                kind = "ACTIVE_TIMEOUT" if phase == ACTIVE else "IDLE_TIMEOUT"
                stats.timeout_events += 1
                self.dev._xlcan_desync = True
                message = "%s got=0 nach bounded Peek+ACK-Retry (idempotent)" % phase
            elif reply is None:
                stats.transport_errors += 1
                self._mark_desync()
                message = "reply=None timeout=%r got=%r write_error=%r" % (
                    read_timeout, got, write_error)
            else:
                try:
                    records = a1.parse_rx_reply(reply)
                except ValueError as exc:
                    self._mark_desync()
                    stats.transport_errors += 1
                    message = "RX-Formatfehler: %s" % exc
                else:
                    if not records:
                        kind = "EMPTY"
                        stats.idle_polls += 1
                        stats.empty_replies += 1
                    else:
                        kind = "RECORDS"
                        ended_ms = monotonic_ms(self.started)
                        for rec in records:
                            stats.add_record(rec, phase, ended_ms)
                        if getattr(self.dev, "_xlcan_v020_pump", None) is not None:
                            a1.wire.ack_rx(self.dev, reply)
        if kind == "ERROR" and not message:
            message = "unspecified poll error"
        if kind == "ERROR":
            self.consecutive_errors += 1
        else:
            self.consecutive_errors = 0
        ended_ms = monotonic_ms(self.started)
        after_seq = (stats.all_records[-1]["seq"]
                     if stats.all_records else None)
        row = {
            "poll_index": poll_index,
            "phase": phase,
            "start_ms": "%.3f" % started_ms,
            "end_ms": "%.3f" % ended_ms,
            "kind": kind,
            "n": len(records),
            "got": getattr(self.dev, "_xlcan_last_got", 0),
            "read_timeout": getattr(self.dev, "_xlcan_last_read_timeout", False),
            "write_error": getattr(self.dev, "_xlcan_last_write_error", None),
            "reply_op": getattr(self.dev, "_xlcan_last_reply_op", None),
            "reply_len": getattr(self.dev, "_xlcan_last_reply_len", None),
            "desync": getattr(self.dev, "_xlcan_desync", False),
            "idle_delta": stats.idle_polls - before_idle,
            "transport_delta": stats.transport_errors - before_errors,
            "timeout_delta": stats.timeout_events - before_timeouts,
            "message": message,
        }
        stats.poll_rows.append(row)
        if row["transport_delta"]:
            stats.error_rows.append({
                "poll_index": poll_index,
                "phase": phase,
                "monotonic_ms": "%.3f" % ended_ms,
                "kind": kind,
                "previous_received_seq": before_seq,
                "last_received_seq": after_seq,
                "record_index_at_error": stats.received,
                "arrival_index_at_error": len(stats.all_records),
                "next_expected_seq_at_error": len(stats.all_records) % 256,
                "next_received_seq": None,
                "next_received_monotonic_ms": None,
                "next_received_arrival_index": None,
                "got": row["got"],
                "reply_op": row["reply_op"],
                "reply_len": row["reply_len"],
                "message": message,
            })
            log("T3 %s Poll %d: %s" % (phase, poll_index, message))
        if row["timeout_delta"]:
            log("T3 %s Poll %d: %s" % (phase, poll_index, message))
        if self.consecutive_errors >= 5:
            raise RuntimeError("fuenf aufeinanderfolgende T3-Transportfehler")
        return kind, len(records)

    def drain_round(self, phase):
        self.stats.drain_rounds += 1
        received = 0
        for _ in range(MAX_POLLS_PER_ROUND):
            kind, count = self.poll_once(phase)
            if kind != "RECORDS":
                break
            received += count
            if count < RX_BATCH_FULL:
                break
        return received

    def sleep_after_round(self, received):
        if received:
            self.idle_backoff = 0.001
            time.sleep(0.002)
            return
        time.sleep(self.idle_backoff)
        self.idle_backoff = min(0.010, self.idle_backoff * 2)

    def run(self, proc, handle, log_path):
        phase = PREFLIGHT
        phase_started = time.monotonic()
        tail_started = None
        active_started = None
        try:
            while True:
                now = time.monotonic()
                text = log_path.read_text(errors="replace")
                first_tx = TX_RE.search(text)
                completed = "Senden fertig:" in text
                if phase == PREFLIGHT and first_tx:
                    if not preflight_before_first_tx(text):
                        raise RuntimeError("Erster TX ohne vorherigen Preflight GRUEN")
                    phase = ACTIVE
                    phase_started = now
                    active_started = now
                    log("T3 Phase ACTIVE bei monotonic ms=%.3f" %
                        monotonic_ms(self.started))
                if phase == ACTIVE and completed:
                    phase = TAIL
                    phase_started = now
                    tail_started = now
                    log("T3 Phase TAIL fuer 2.000 s bei monotonic ms=%.3f" %
                        monotonic_ms(self.started))
                if phase == TAIL and now - tail_started >= TAIL_SECONDS:
                    break
                if phase == PREFLIGHT and now - phase_started > 60.0:
                    raise RuntimeError("T3 Preflight-Timeout")
                if phase == ACTIVE and now - phase_started > 180.0:
                    raise RuntimeError("T3 ACTIVE-Timeout")
                rc = proc.poll()
                if rc is not None and phase == PREFLIGHT:
                    raise RuntimeError("Orakel vor erster TX beendet: rc=%s" % rc)
                if rc is not None and phase == ACTIVE and not completed:
                    raise RuntimeError("Orakel vor Abschluss beendet: rc=%s" % rc)
                received = self.drain_round(phase)
                self.sleep_after_round(received)
            rc = proc.wait(timeout=10.0)
            return rc, active_started, tail_started
        finally:
            cleanup_error = None
            try:
                if proc.poll() is None:
                    proc.kill()
            except Exception as exc:
                cleanup_error = exc
            try:
                proc.wait(timeout=5.0)
            except Exception as exc:
                if cleanup_error is None:
                    cleanup_error = exc
            try:
                handle.close()
            except Exception as exc:
                if cleanup_error is None:
                    cleanup_error = exc
            if cleanup_error is not None:
                if sys.exc_info()[0] is None:
                    raise cleanup_error
                log("T3 Cleanup-Fehler nach primaerem Fehler: %s" % cleanup_error)


def confirmation_path(artifact_dir):
    return artifact_dir.with_name(artifact_dir.name + "-confirmation.log")


def prepare_attempt_dir(artifact_dir, host_log_active=False):
    if artifact_dir.exists() and any(artifact_dir.iterdir()):
        allowed = {"host.log"} if host_log_active else set()
        existing = {path.name for path in artifact_dir.iterdir()}
        if existing - allowed:
            raise RuntimeError("Attempt-Verzeichnis nicht leer; keine Ueberschreibung: %s" %
                               artifact_dir)
    artifact_dir.mkdir(parents=True, exist_ok=True)


def verify_prerequisites(artifact_dir):
    confirmation = confirmation_path(artifact_dir)
    text = confirmation.read_text()
    fields = {}
    for line in text.splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            fields[key] = value
    pin_path = artifact_dir.parent / "script-pins.txt"
    pin_digest = hashlib.sha256(pin_path.read_bytes()).hexdigest()
    nonce = os.environ.get("T3_CONFIRMATION_NONCE", "")
    if ("T3_STROMZYKLUS_BESTAETIGT" not in text or
            fields.get("ORAKEL_BEREIT") != ORACLE_PORT):
        raise RuntimeError("Stromzyklus-/Orakelbestaetigung fehlt oder ist ungueltig")
    if (not re.fullmatch(r"[0-9a-f]{32}", nonce) or
            fields.get("T3_NONCE") != nonce):
        raise RuntimeError("Interaktiver Bestaetigungs-Nonce fehlt oder passt nicht")
    if fields.get("T3_ATTEMPT") != artifact_dir.name:
        raise RuntimeError("Bestaetigung gehoert zu einem anderen Attempt")
    if fields.get("T3_PIN_SHA256") != pin_digest:
        raise RuntimeError("Bestaetigung ist nicht an die aktuelle Pin-Datei gebunden")
    if fields.get("FW_MD5") != EXPECTED_MD5:
        raise RuntimeError("Bestaetigung ist nicht an die FW-MD5 gebunden")
    try:
        timestamp = dt.datetime.strptime(
            fields["timestamp_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(
                tzinfo=dt.timezone.utc)
    except (KeyError, ValueError) as exc:
        raise RuntimeError("Bestaetigungs-Zeitstempel fehlt oder ist ungueltig") from exc
    age = (dt.datetime.now(dt.timezone.utc) - timestamp).total_seconds()
    if not 0 <= age <= 900:
        raise RuntimeError("Bestaetigung ist aelter als 15 Minuten oder liegt in der Zukunft")

    pins = {}
    for line in pin_path.read_text().splitlines():
        if not line.strip():
            continue
        digest, relpath = line.split(None, 1)
        pins[relpath.strip()] = digest
    for relpath in PIN_RELPATHS:
        if relpath not in pins:
            raise RuntimeError("SHA-256-Pin fehlt: %s" % relpath)
        actual = hashlib.sha256((REPO_ROOT / relpath).read_bytes()).hexdigest()
        if actual != pins[relpath]:
            raise RuntimeError("SHA-256-Mismatch: %s" % relpath)
    return pin_path, confirmation


class Tee:
    def __init__(self, *streams):
        self.streams = streams

    def write(self, data):
        for stream in self.streams:
            stream.write(data)
        return len(data)

    def flush(self):
        for stream in self.streams:
            stream.flush()


def atomic_write_text(path, text):
    """Publish a complete artifact atomically; never expose a partial CSV."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(
                mode="w", encoding="utf-8", newline="", dir=path.parent,
                prefix=path.name + ".", suffix=".tmp", delete=False) as handle:
            temporary = Path(handle.name)
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        # Alle fehleranfaelligen Directory-Operationen liegen VOR dem Publish.
        # os.replace ist der letzte fehlerfaelle Schritt: Nach seinem Erfolg
        # kann kein spaeterer fsync/close-Fehler mehr GRUEN sichtbar machen.
        directory_fd = os.open(path.parent, os.O_RDONLY)
        try:
            os.fsync(directory_fd)
        finally:
            os.close(directory_fd)
        os.replace(temporary, path)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def write_csv(path, fieldnames, rows):
    output = io.StringIO(newline="")
    writer = csv.DictWriter(output, fieldnames=fieldnames)
    writer.writeheader()
    writer.writerows(rows)
    atomic_write_text(path, output.getvalue())


def write_summary(path, rows):
    output = io.StringIO(newline="")
    writer = csv.writer(output)
    writer.writerow(["check", "expected", "actual", "ok"])
    writer.writerows(rows)
    atomic_write_text(path, output.getvalue())


def run(args):
    artifact_dir = Path(args.artifact_dir).resolve()
    prepare_attempt_dir(artifact_dir, getattr(args, "host_log_active", False))
    image = Path(args.image).resolve()
    oracle_script = REPO_ROOT / ORACLE_SCRIPT_REL
    summary = []
    diag_rows = {}
    stats = T3Stats()
    dev = None
    runtime_started = False
    started = time.monotonic()

    def check(name, expected, actual, ok):
        summary.append([name, expected, actual, int(bool(ok))])
        log("CHECK %-30s expected=%s actual=%s => %s" %
            (name, expected, actual, "GRUEN" if ok else "ROT"))
        return bool(ok)

    def write_dynamic_artifacts():
        stats.finalize_error_rows()
        if stats.poll_rows:
            write_csv(artifact_dir / "t3_polls.csv",
                      list(stats.poll_rows[0]), stats.poll_rows)
        else:
            write_csv(artifact_dir / "t3_polls.csv", ["poll_index"], [])
        if stats.all_records:
            write_csv(artifact_dir / "t3_records.csv",
                      list(stats.all_records[0]), stats.all_records)
        else:
            write_csv(artifact_dir / "t3_records.csv", ["arrival_index"], [])
        if stats.error_rows:
            write_csv(artifact_dir / "t3_timeouts.csv",
                      list(stats.error_rows[0]), stats.error_rows)
        else:
            write_csv(artifact_dir / "t3_timeouts.csv", ["poll_index"], [])
        atomic_write_text(
            artifact_dir / "t3_diag.json",
            json.dumps(diag_rows, indent=2, sort_keys=True) + "\n")
        sys.stdout.flush()
        sys.stderr.flush()

    try:
        pin_path, confirmation = verify_prerequisites(artifact_dir)
        shutil.copyfile(pin_path, artifact_dir / "script-pins.txt")
        shutil.copyfile(confirmation, artifact_dir / "user-confirmation.log")
        check("prerequisites_pins_confirmation", "gueltig", "gueltig", True)

        image_md5 = hashlib.md5(image.read_bytes()).hexdigest()
        if not check("normal_build_md5", EXPECTED_MD5, image_md5,
                     image_md5 == EXPECTED_MD5):
            write_dynamic_artifacts()
            write_summary(artifact_dir / "t3.csv", summary)
            return 2
        dev = a1.open_device(1)
        a1.fwloader.drain(dev)
        if a1.fwloader.query_identity(dev) != "boot":
            raise RuntimeError("Bootcode-Gate fehlgeschlagen; Stromzyklus noetig")
        check("bootcode_gate", "boot", "boot", True)
        a1.fwloader.identity_41(dev)
        a1.fwloader.download(dev, image.read_bytes())
        a1.fwloader.start(dev)
        a1.drain_for(dev, 0.2)
        runtime_started = True
        active = a1.active_config_value(dev)
        if not check("runtime_usb_config", 1, active, active == 1):
            raise RuntimeError("Runtime nicht in Config 1")
        ident = a1.ident_with_retries(dev, EXPECTED_IDENT)
        if not check("runtime_ident", EXPECTED_IDENT, ident,
                     ident == EXPECTED_IDENT):
            raise RuntimeError("Runtime-Ident fehlgeschlagen")
        payload = struct.pack("<IIB", 500000, 0, 0)
        reply = a1.wire.send_op(dev, 0x25, payload,
                                 read_timeout_ms=500, reply_budget_s=2.0)
        if not check("op25_config_start_ch0", "rc=0",
                     reply.hex() if reply is not None else "NO_REPLY",
                     a1.config_reply_ok(reply)):
            raise RuntimeError("0x25 Config/Start fehlgeschlagen")

        try:
            baseline = read_diag(dev)
            diag_rows["baseline"] = baseline
            baseline_ok = baseline_diag_ok(baseline)
        except DiagError as exc:
            diag_rows["baseline"] = exc.evidence
            baseline_ok = False
            log("T3 Baseline-Diag-Fehler: %s" % exc)
        if not check("baseline_diag", "rx=0 err=0 busoff=0 overrun=0",
                     diag_rows["baseline"], baseline_ok):
            raise RuntimeError("Diag-Baseline nicht grün")

        proc, handle, log_path = a1.start_oracle(
            oracle_script, ORACLE_PORT, artifact_dir, "t3_oracle",
            ["--send", str(TOTAL_FRAMES), "--interval", "%.3f" % ORACLE_INTERVAL])
        pump = T3Pump(dev, stats, started)
        rc, active_started, tail_started = pump.run(proc, handle, log_path)
        active_elapsed = tail_started - active_started
        diag_rows["timing"] = {
            "active_started_monotonic": active_started,
            "tail_started_monotonic": tail_started,
            "active_elapsed_seconds": active_elapsed,
            "tail_seconds": TAIL_SECONDS,
        }
        oracle_text = log_path.read_text(errors="replace")
        check("oracle_rc", 0, rc, rc == 0)
        preflight_ok = preflight_before_first_tx(oracle_text)
        check("preflight_green", "GRUEN vor TX 001", preflight_ok, preflight_ok)
        timing = parse_oracle_timing(oracle_text)
        check("oracle_tx_frames", TOTAL_FRAMES, timing["tx_frames"],
              timing["tx_frames"] == TOTAL_FRAMES)
        check("oracle_tx_sequence", "1..12000", timing["sequence_ok"],
              timing["sequence_ok"])
        check("oracle_interval", ORACLE_INTERVAL, timing["interval"],
              timing["interval"] == ORACLE_INTERVAL)
        check("oracle_completed", "1 Abschluss nach letztem TX",
              timing["completed"], timing["completed"])
        check("oracle_timestamp_order", "chronologisch",
              timing["timestamp_order_ok"], timing["timestamp_order_ok"])
        check("oracle_elapsed", ">= %.3f" % timing["minimum_s"],
              timing["elapsed_s"], timing["elapsed_ok"])
        check("active_window_elapsed", ">= %.3f" % timing["minimum_s"],
              active_elapsed, active_elapsed + 1e-9 >= timing["minimum_s"])
        active_polls = stats.phase_polls[ACTIVE]
        check("active_polls", "> 0", active_polls, active_polls > 0)

        log("HOST-STOP: RX-Pump beendet; CAN-Controller bleibt on-bus")
        def deliver_final_records(records):
            raw = a1.wire.v020.build_reply(1, records)
            parsed = a1.parse_rx_reply(raw)
            ended_ms = monotonic_ms(started)
            for rec in parsed:
                stats.add_record(rec, TAIL, ended_ms)
        rx_clean = a1.wire._v020_finish_rx(
            dev, deliver=deliver_final_records)
        check("host_stop_peek_ack_empty", "bestaetigtes n=0", rx_clean, rx_clean)
        try:
            if not rx_clean:
                raise DiagError("OP21 Staging nicht leer", {"rx_clean": False})
            final = read_diag(dev)
            diag_rows["final"] = final
            final_ok = final_diag_ok(final)
        except DiagError as exc:
            diag_rows["final"] = exc.evidence
            final_ok = False
            log("T3 Final-Diag-Fehler (ROT, Cleanup laeuft weiter): %s" % exc)
        check("final_diag", "rx=12000 err=0 busoff=0 overrun=0 state=4 ring=0/0/0",
              diag_rows["final"], final_ok)
        try:
            final_ident = a1.ident_with_retries(dev, EXPECTED_IDENT)
            final_ident_ok = final_ident == EXPECTED_IDENT
        except Exception as exc:
            final_ident = {"error": str(exc)}
            final_ident_ok = False
            log("T3 Final-Ident-Fehler (ROT, Frame-Gates laufen weiter): %s" % exc)
        check("host_stop_final_ident", EXPECTED_IDENT, final_ident,
              final_ident_ok)
        try:
            final_config = a1.active_config_value(dev)
            final_config_ok = final_config == 1
        except Exception as exc:
            final_config = {"error": str(exc)}
            final_config_ok = False
            log("T3 Final-Config-Fehler (ROT, Frame-Gates laufen weiter): %s" % exc)
        check("host_stop_usb_config", 1, final_config, final_config_ok)

        check("frame_total", TOTAL_FRAMES, stats.received,
              stats.received == TOTAL_FRAMES)
        check("frame_order_errors", 0, stats.order_errors,
              stats.order_errors == 0)
        check("frame_missing", 0, stats.missing_records(),
              stats.missing_records() == 0)
        check("frame_duplicates", 0, stats.duplicate_records(),
              stats.duplicate_records() == 0)
        check("unexpected_frames", 0, stats.unexpected_frames,
              stats.unexpected_frames == 0)
        check("preflight_records", 0, stats.preflight_records,
              stats.preflight_records == 0)
        check("transport_errors", 0, stats.transport_errors,
              stats.transport_errors == 0)
        check("idle_polls_report", "Messwert (gueltige n=0)", stats.idle_polls, True)
        check("timeout_events_report", "Messwert (idempotent, kein Transportfehler)",
              stats.timeout_events, True)
        check("empty_replies_report", "Messwert", stats.empty_replies, True)
        check("drain_rounds_report", "Messwert", stats.drain_rounds, True)
        check("frame_gate", "alle Frame-Gates", stats.frame_gate_ok(),
              stats.frame_gate_ok())

        overall = all(row[3] for row in summary)
        verdict = "GRUEN" if overall else "ROT"
        # Das Gesamturteil wird erst NACH erfolgreichem, atomarem Schreiben
        # aller Ergebnisdateien als GRUEN protokolliert.
        summary.append(["T3_gesamt", "alle Gates GRUEN", verdict,
                        int(overall)])
        write_dynamic_artifacts()
        if overall and getattr(args, "defer_green_until_host_log_close", False):
            # main() hat host.log noch offen. Bis zu dessen erfolgreichem
            # flush/fsync/close bleibt die oeffentliche Summary ausdrücklich ROT.
            final_rows = [list(row) for row in summary]
            provisional_rows = [list(row) for row in summary]
            provisional_rows[-1][2] = "ROT (Hostlog-Abschluss ausstehend)"
            provisional_rows[-1][3] = 0
            summary_path = artifact_dir / "t3.csv"
            write_summary(summary_path, provisional_rows)
            args._t3_pending_green = {
                "path": summary_path,
                "final_rows": final_rows,
                "provisional_rows": provisional_rows,
            }
            log("T3 ALLE GATES ERFUELLT; HOSTLOG-CLOSE VOR FINALEM URTEIL")
            sys.stdout.flush()
            sys.stderr.flush()
            return 0
        write_summary(artifact_dir / "t3.csv", summary)
        log("CHECK %-30s expected=%s actual=%s => %s" %
            ("T3_gesamt", "alle Gates GRUEN", verdict, verdict))
        log("T3 URTEIL: %s" % verdict)
        sys.stdout.flush()
        sys.stderr.flush()
        return 0 if overall else 1
    except Exception as exc:
        log("T3 ABBRUCH: %s; URTEIL ROT" % exc)
        # Ein spaeter Artefakt-Schreibfehler darf ein zuvor berechnetes
        # GRUEN nie stehen lassen. Die erneute Summary enthaelt dann ROT.
        for row in summary:
            if row[0] == "T3_gesamt":
                row[2] = "ROT"
                row[3] = 0
        if runtime_started and dev is not None:
            try:
                if not a1.wire._drain_in(dev):
                    raise RuntimeError("EP_IN vor Final-Ident nicht drainbar")
                dev._xlcan_desync = False
                a1.ident_with_retries(dev, EXPECTED_IDENT, attempts=2)
            except Exception as ident_exc:
                log("Finaler Ident nach Abbruch fehlgeschlagen: %s" % ident_exc)
        check("T3_abort", "kein Abbruch", str(exc), False)
        artifact_errors = []
        try:
            write_dynamic_artifacts()
        except Exception as artifact_exc:
            artifact_errors.append(artifact_exc)
            log("T3 Artefakt-Schreibfehler: %s" % artifact_exc)
        try:
            write_summary(artifact_dir / "t3.csv", summary)
        except Exception as artifact_exc:
            artifact_errors.append(artifact_exc)
            log("T3 Summary-Schreibfehler: %s" % artifact_exc)
        log("T3 URTEIL: ROT%s" % (
            " (Artefakte unvollstaendig)" if artifact_errors else ""))
        return 1
    finally:
        if dev is not None:
            try:
                usb.util.dispose_resources(dev)
            except Exception as exc:
                log("USB-Cleanup-Warnung (kein Gate): %s" % exc)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image")
    parser.add_argument("--artifact-dir", default=str(DEFAULT_ARTIFACT_DIR))
    args = parser.parse_args(argv)
    artifact_dir = Path(args.artifact_dir).resolve()
    prepare_attempt_dir(artifact_dir, False)
    host_handle = (artifact_dir / "host.log").open("x", encoding="utf-8")
    args.host_log_active = True
    args.defer_green_until_host_log_close = True
    old_stdout, old_stderr = sys.stdout, sys.stderr
    sys.stdout = Tee(old_stdout, host_handle)
    sys.stderr = Tee(old_stderr, host_handle)
    failure = None
    rc = 1
    try:
        rc = run(args)
        sys.stdout.flush()
        sys.stderr.flush()
        host_handle.flush()
        os.fsync(host_handle.fileno())
    except Exception as exc:
        failure = exc
        rc = 1
    finally:
        sys.stdout, sys.stderr = old_stdout, old_stderr
    try:
        host_handle.close()
    except Exception as exc:
        if failure is None:
            failure = exc
        rc = 1

    pending = getattr(args, "_t3_pending_green", None)
    if pending is not None and rc != 0 and failure is None:
        # Auch ein bereits von run() behandelter Fehler darf durch das
        # noch vorhandene Pending-Objekt nicht zu GRUEN publik werden.
        failure = RuntimeError("run() meldete RC=%d trotz Pending-Green" % rc)
    if pending is not None and failure is None:
        try:
            # Erster und einziger Publikationspunkt fuer GRUEN. Danach finden
            # keine Hostlog- oder anderen Artefakt-Schreibzugriffe mehr statt.
            write_summary(pending["path"], pending["final_rows"])
        except Exception as exc:
            failure = exc
            rc = 1

    if failure is not None:
        if pending is not None:
            rows = [list(row) for row in pending["provisional_rows"]]
            rows.append(["T3_abort", "Hostlog/Artefakte fehlerfrei",
                         str(failure), 0])
            try:
                write_summary(pending["path"], rows)
            except Exception:
                # Die atomare Provisorium-Summary ist bereits ROT.
                pass
        try:
            print("T3 URTEIL: ROT (Hostlog-/Artefaktfehler: %s)" % failure,
                  file=old_stderr, flush=True)
        except Exception:
            pass
        return 1
    if pending is not None:
        try:
            print("T3 URTEIL: GRUEN (Hostlog geschlossen; t3.csv atomar "
                  "publiziert)", file=old_stdout, flush=True)
        except Exception:
            pass
        return 0
    return rc


if __name__ == "__main__":
    sys.exit(main())
