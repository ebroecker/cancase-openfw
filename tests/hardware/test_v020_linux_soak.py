#!/usr/bin/env python3
import contextlib
import csv
import datetime as dt
import hashlib
import io
import json
import os
import struct
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import v020_linux_soak as t3
import v020_config1 as a1
import v020_peek_ack as v020


def rx_reply(records):
    return v020.build_reply(1, records)


def rx_record(seq, tick=1000):
    data = bytes([seq]) + b"\xA5" * 7
    return struct.pack("<IBBBBI8s", tick + seq, 0, 0, 0, 8,
                       a1.ORACLE_ID, data)


def rec(seq, tick=1000):
    return {
        "tick": tick + seq, "ch": 0, "ext": 0, "rtr": 0, "dlc": 8,
        "id": a1.ORACLE_ID, "data": bytes([seq]) + b"\xA5" * 7,
    }


def config_reply():
    return struct.pack("<HHIII", 0x90, 0, 0x25, 0, 1) + b"\0"


def diag_values(rx_count, ring_used=0, state=4):
    return {
        "rx_count": rx_count, "err": 0, "busoff_count": 0,
        "overrun_count": 0, "fw_state": state, "ring_used": ring_used,
        "ring_head": 0, "ring_tail": 0, "raw_hex": "00",
        "tx_count": 0, "last_tx_rc": -1000, "txerr": 0, "rxerr": 0,
    }


def diag_reply(rx_count, head=0, tail=0, used=0, state=4):
    p = bytearray(42)
    struct.pack_into("<III", p, 4, 0, rx_count, 0)
    struct.pack_into("<i", p, 19, -1000)
    p[16], p[17], p[18] = head, tail, used
    p[24] = state
    return struct.pack("<HHIII", 0x90, 0, 0x46, 0, 42) + bytes(p)


class CounterTests(unittest.TestCase):
    def setUp(self):
        self.dev = SimpleNamespace(
            _xlcan_last_op=0x21, _xlcan_last_got=0,
            _xlcan_last_read_timeout=True, _xlcan_last_write_error=None,
            _xlcan_last_reply_op=None, _xlcan_last_reply_len=None,
            _xlcan_desync=False)

    def test_active_timeout_is_idempotent_not_transport_error_or_idle(self):
        stats = t3.T3Stats()
        pump = t3.T3Pump(self.dev, stats, time.monotonic())
        with mock.patch.object(a1.wire, "send_op", return_value=None):
            kind, _ = pump.poll_once(t3.ACTIVE)
        self.assertEqual(kind, "ACTIVE_TIMEOUT")
        self.assertEqual(stats.transport_errors, 0)
        self.assertEqual(stats.timeout_events, 1)
        self.assertEqual(stats.idle_polls, 0)
        self.assertEqual(pump.consecutive_errors, 0)

    def test_short_write_after_timeout_is_transport_error(self):
        stats = t3.T3Stats()
        pump = t3.T3Pump(self.dev, stats, time.monotonic())
        self.dev._xlcan_last_error = "short OUT write"
        with mock.patch.object(a1.wire, "send_op", return_value=None):
            kind, _ = pump.poll_once(t3.ACTIVE)
        self.assertEqual(kind, "ERROR")
        self.assertEqual(stats.transport_errors, 1)
        self.assertEqual(stats.timeout_events, 0)

    def test_error_expectation_uses_global_arrival_index(self):
        stats = t3.T3Stats()
        unexpected = rec(7)
        unexpected["id"] = 0x123
        stats.add_record(unexpected, t3.ACTIVE, 0)
        pump = t3.T3Pump(self.dev, stats, time.monotonic())
        self.dev._xlcan_last_got = 5  # partial reply: real transport error
        with mock.patch.object(a1.wire, "send_op", return_value=None):
            pump.poll_once(t3.ACTIVE)
        row = stats.error_rows[0]
        self.assertEqual(row["previous_received_seq"], 7)
        self.assertEqual(row["arrival_index_at_error"], 1)
        self.assertEqual(row["next_expected_seq_at_error"], 1)

    def test_preflight_and_tail_timeouts_are_separate_not_idle_replies(self):
        for phase in (t3.PREFLIGHT, t3.TAIL):
            stats = t3.T3Stats()
            pump = t3.T3Pump(self.dev, stats, time.monotonic())
            with mock.patch.object(a1.wire, "send_op", return_value=None):
                kind, _ = pump.poll_once(phase)
            self.assertEqual(kind, "IDLE_TIMEOUT")
            self.assertEqual(stats.idle_polls, 0)
            self.assertEqual(stats.timeout_events, 1)
            self.assertEqual(stats.transport_errors, 0)

    def test_valid_empty_reply_is_idle_not_error(self):
        stats = t3.T3Stats()
        pump = t3.T3Pump(self.dev, stats, time.monotonic())
        self.dev._xlcan_last_read_timeout = False
        self.dev._xlcan_last_got = 9
        with mock.patch.object(a1.wire, "send_op",
                               return_value=rx_reply([])):
            kind, _ = pump.poll_once(t3.ACTIVE)
        self.assertEqual(kind, "EMPTY")
        self.assertEqual(stats.idle_polls, 1)
        self.assertEqual(stats.empty_replies, 1)
        self.assertEqual(stats.transport_errors, 0)

    def test_drain_round_continues_only_on_full_batch_and_caps_at_four(self):
        stats = t3.T3Stats()
        pump = t3.T3Pump(self.dev, stats, time.monotonic())
        with mock.patch.object(pump, "poll_once",
                               side_effect=[("RECORDS", 16)] * 4) as poll:
            received = pump.drain_round(t3.ACTIVE)
        self.assertEqual(received, 64)
        self.assertEqual(poll.call_count, 4)
        with mock.patch.object(pump, "poll_once",
                               side_effect=[("RECORDS", 16), ("RECORDS", 5),
                                            ("RECORDS", 16)]) as poll:
            received = pump.drain_round(t3.ACTIVE)
        self.assertEqual(received, 21)
        self.assertEqual(poll.call_count, 2)


class FrameAndDiagTests(unittest.TestCase):
    def test_exact_physical_order_is_green(self):
        stats = t3.T3Stats(total=512)
        for index in range(512):
            stats.add_record(rec(index % 256, index), t3.ACTIVE, index)
        self.assertTrue(stats.frame_gate_ok())
        self.assertEqual(stats.order_errors, 0)
        self.assertEqual(stats.missing_records(), 0)
        self.assertEqual(stats.duplicate_records(), 0)

    def test_missing_and_duplicate_are_rot(self):
        missing = t3.T3Stats(total=512)
        for index in range(512):
            if index != 17:
                missing.add_record(rec(index % 256, index), t3.ACTIVE, index)
        self.assertFalse(missing.frame_gate_ok())
        self.assertEqual(missing.missing_records(), 1)
        self.assertGreater(missing.order_errors, 0)

        duplicate = t3.T3Stats(total=512)
        for index in range(512):
            duplicate.add_record(rec(index % 256, index), t3.ACTIVE, index)
        duplicate.add_record(rec(0), t3.TAIL, 9999)
        self.assertFalse(duplicate.frame_gate_ok())
        self.assertEqual(duplicate.duplicate_records(), 1)

    def test_unexpected_and_preflight_records_are_rot(self):
        stats = t3.T3Stats(total=1)
        stats.add_record(rec(0), t3.PREFLIGHT, 0)
        self.assertEqual(stats.preflight_records, 1)
        self.assertFalse(stats.frame_gate_ok())
        other = rec(0)
        other["id"] = 0x123
        stats = t3.T3Stats(total=1)
        stats.add_record(other, t3.ACTIVE, 0)
        self.assertEqual(stats.unexpected_frames, 1)
        self.assertFalse(stats.frame_gate_ok())

    def test_diag_gates_and_ring_offsets(self):
        self.assertTrue(t3.baseline_diag_ok(diag_values(0)))
        self.assertTrue(t3.final_diag_ok(diag_values(12000)))
        self.assertFalse(t3.final_diag_ok(diag_values(11999)))
        self.assertFalse(t3.final_diag_ok(diag_values(12000, ring_used=1)))
        self.assertFalse(t3.final_diag_ok(diag_values(12000, state=2)))
        dev = object()
        with mock.patch.object(a1.wire, "send_op",
                               return_value=diag_reply(12000, 1, 2, 3)):
            diag = t3.read_diag(dev)
        self.assertEqual((diag["ring_head"], diag["ring_tail"],
                          diag["ring_used"]), (1, 2, 3))

    def test_oracle_sequence_and_completion_gates(self):
        lines = ["[00:00:00] Stick-Preflight GRUEN"]
        for seq in range(1, 4):
            lines.append("[00:00:00] TX %03d: t7A1800A5A5A5A5A5A5A5" % seq)
        lines.append("[00:00:00] Senden fertig: 3 Frames auf 0x7A1, "
                     "Intervall 0.005 s")
        timing = t3.parse_oracle_timing("\n".join(lines), 3, 0.005)
        self.assertTrue(timing["ok"])
        self.assertTrue(timing["sequence_ok"])
        self.assertTrue(timing["completed"])
        bad = t3.parse_oracle_timing("\n".join(lines).replace("TX 002", "TX 003"),
                                     3, 0.005)
        self.assertFalse(bad["sequence_ok"])


class EvidenceTests(unittest.TestCase):
    def test_unexpected_records_remain_in_global_arrival_log(self):
        stats = t3.T3Stats(total=2)
        stats.add_record(rec(0), t3.ACTIVE, 0)
        other = rec(1)
        other["id"] = 0x123
        stats.add_record(other, t3.ACTIVE, 1)
        stats.add_record(rec(1), t3.ACTIVE, 2)
        self.assertEqual(len(stats.all_records), 3)
        self.assertEqual(len(stats.records), 2)
        self.assertEqual([row["arrival_index"] for row in stats.all_records],
                         [0, 1, 2])
        self.assertEqual(stats.all_records[1]["record_kind"], "unexpected")
        self.assertEqual(stats.all_records[1]["order_ok"], 1)
        self.assertEqual(stats.all_records[2]["expected_seq"], 2)
        self.assertEqual(stats.all_records[2]["order_ok"], 0)
        self.assertEqual(stats.order_errors, 1)

    def test_unexpected_record_with_wrong_global_sequence_is_order_error(self):
        stats = t3.T3Stats(total=1)
        other = rec(9)
        other["id"] = 0x123
        stats.add_record(other, t3.ACTIVE, 0)
        self.assertEqual(stats.all_records[0]["order_ok"], 0)
        self.assertEqual(stats.order_errors, 1)
        self.assertEqual(stats.unexpected_frames, 1)

    def test_error_row_gets_next_actually_received_sequence(self):
        stats = t3.T3Stats(total=2)
        stats.error_rows.append({"arrival_index_at_error": 0})
        stats.add_record(rec(0), t3.ACTIVE, 10)
        stats.add_record(rec(1), t3.ACTIVE, 20)
        stats.finalize_error_rows()
        row = stats.error_rows[0]
        self.assertEqual(row["next_received_seq"], 0)
        self.assertEqual(row["next_received_monotonic_ms"], "10.000")
        self.assertEqual(row["next_received_arrival_index"], 0)

    def test_next_actual_record_can_be_unexpected(self):
        stats = t3.T3Stats(total=2)
        stats.error_rows.append({"arrival_index_at_error": 0})
        other = rec(7)
        other["id"] = 0x123
        stats.add_record(other, t3.ACTIVE, 10)
        stats.add_record(rec(0), t3.ACTIVE, 20)
        stats.finalize_error_rows()
        row = stats.error_rows[0]
        self.assertEqual(row["next_received_seq"], 7)
        self.assertEqual(row["next_received_arrival_index"], 0)
        self.assertEqual(row["next_received_monotonic_ms"], "10.000")


class PrerequisiteTests(unittest.TestCase):
    def test_hash_and_confirmation_are_enforced(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            artifact = root / "attempt1"
            lines = []
            for relpath in t3.PIN_RELPATHS:
                digest = hashlib.sha256(
                    (t3.REPO_ROOT / relpath).read_bytes()).hexdigest()
                lines.append("%s  %s" % (digest, relpath))
            pin_path = root / "script-pins.txt"
            pin_path.write_text("\n".join(lines) + "\n")
            pin_digest = hashlib.sha256(pin_path.read_bytes()).hexdigest()
            nonce = "0123456789abcdef0123456789abcdef"
            timestamp = dt.datetime.now(dt.timezone.utc).strftime(
                "%Y-%m-%dT%H:%M:%SZ")
            confirmation_text = (
                "timestamp_utc=%s\nT3_STROMZYKLUS_BESTAETIGT\n"
                "ORAKEL_BEREIT=/dev/ttyUSB0\nT3_NONCE=%s\n"
                "T3_ATTEMPT=attempt1\nT3_PIN_SHA256=%s\nFW_MD5=%s\n" %
                (timestamp, nonce, pin_digest, t3.EXPECTED_MD5))
            (root / "attempt1-confirmation.log").write_text(confirmation_text)
            with mock.patch.dict(os.environ,
                                 {"T3_CONFIRMATION_NONCE": nonce}):
                pin, confirmation = t3.verify_prerequisites(artifact)
                self.assertEqual(pin, pin_path)
                self.assertEqual(confirmation,
                                 root / "attempt1-confirmation.log")
                with self.assertRaises(RuntimeError):
                    with mock.patch.dict(os.environ,
                                         {"T3_CONFIRMATION_NONCE": "f" * 32}):
                        t3.verify_prerequisites(artifact)
            lines[0] = ("0" if lines[0][0] != "0" else "1") + lines[0][1:]
            pin_path.write_text("\n".join(lines) + "\n")
            with mock.patch.dict(os.environ,
                                 {"T3_CONFIRMATION_NONCE": nonce}):
                with self.assertRaises(RuntimeError):
                    t3.verify_prerequisites(artifact)

    def test_atomic_write_preserves_previous_file_on_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t3.csv"
            path.write_text("old-complete-artifact\n")
            with mock.patch.object(t3.os, "replace",
                                   side_effect=OSError("injected replace failure")):
                with self.assertRaises(OSError):
                    t3.atomic_write_text(path, "new-partial-artifact\n")
            self.assertEqual(path.read_text(), "old-complete-artifact\n")
            self.assertEqual(list(Path(tmp).glob("*.tmp")), [])

    def test_directory_fsync_failure_happens_before_replace(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t3.csv"
            path.write_text("old-complete-artifact\n")
            with mock.patch.object(t3.os, "fsync",
                                   side_effect=[None, OSError("directory fsync")]), \
                 mock.patch.object(t3.os, "replace") as replace:
                with self.assertRaises(OSError):
                    t3.atomic_write_text(path, "new-artifact\n")
            replace.assert_not_called()
            self.assertEqual(path.read_text(), "old-complete-artifact\n")

    def test_attempt_directory_cannot_be_overwritten(self):
        with tempfile.TemporaryDirectory() as tmp:
            artifact = Path(tmp) / "attempt1"
            artifact.mkdir()
            (artifact / "t3.csv").write_text("old")
            with self.assertRaises(RuntimeError):
                t3.prepare_attempt_dir(artifact, False)
            self.assertEqual((artifact / "t3.csv").read_text(), "old")


class PumpAndRunTests(unittest.TestCase):
    def test_tail_runs_for_full_two_seconds(self):
        class Clock:
            def __init__(self):
                self.value = 0.0

            def monotonic(self):
                self.value += 0.25
                return self.value

            def sleep(self, seconds):
                self.value += seconds

        class Proc:
            def poll(self):
                return None

            def wait(self, timeout=None):
                return 0

            def kill(self):
                pass

        clock = Clock()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "oracle.log"
            path.write_text(
                "[00:00:00] Stick-Preflight GRUEN\n"
                "[00:00:00] TX 001: t7A1800A5A5A5A5A5A5A5\n"
                "[00:00:01] Senden fertig: 12000 Frames auf 0x7A1, "
                "Intervall 0.005 s\n")
            stats = t3.T3Stats()
            pump = t3.T3Pump(object(), stats, 0.0)
            with mock.patch.object(t3.time, "monotonic", clock.monotonic), \
                 mock.patch.object(t3.time, "sleep", clock.sleep), \
                 mock.patch.object(pump, "drain_round", return_value=0) as drain, \
                 mock.patch.object(pump, "sleep_after_round"):
                rc, _, tail_started = pump.run(
                    Proc(), mock.Mock(), path)
            self.assertEqual(rc, 0)
            self.assertIsNotNone(tail_started)
            self.assertGreaterEqual(clock.value - tail_started, 2.0)
            self.assertGreaterEqual(drain.call_count, 1)

    def args(self, root, image, md5):
        return SimpleNamespace(
            image=str(image), artifact_dir=str(root / "out"),
            oracle_script=str(root / "oracle.py"),
            oracle_port="/dev/ttyUSB0", expected_ident=a1.EXPECTED_IDENT,
            expected_md5=md5)

    def prerequisites(self, root):
        pin = root / "script-pins.txt"
        pin.write_text("offline-test-pin\n")
        confirmation = root / "out-confirmation.log"
        confirmation.write_text(
            "T3_STROMZYKLUS_BESTAETIGT\nORAKEL_BEREIT=/dev/ttyUSB0\n")
        return pin, confirmation

    def test_wrong_md5_stops_before_usb(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "fw.bin"
            image.write_bytes(b"wrong")
            with mock.patch.object(a1, "open_device") as open_dev, \
                 mock.patch.object(t3, "verify_prerequisites",
                                   return_value=self.prerequisites(root)):
                rc = t3.run(self.args(root, image, a1.NORMAL_BUILD_MD5))
            self.assertEqual(rc, 2)
            open_dev.assert_not_called()

    def test_complete_fake_run_is_green_and_writes_12000_records(self):
        self._run_complete_fake()

    def test_final_diag_and_ident_errors_still_evaluate_frame_gates(self):
        self._run_complete_fake(final_diag_error=True, ident_error=True)

    def test_transient_artifact_write_error_is_rot_not_green(self):
        self._run_complete_fake(fail_summary_once=True)

    def test_persistent_artifact_write_error_is_rot_without_green_verdict(self):
        self._run_complete_fake(fail_summary_persistent=True)

    def test_deferred_green_remains_rot_until_main_publishes(self):
        self._run_complete_fake(defer_green=True)

    def _run_complete_fake(self, final_diag_error=False, ident_error=False,
                           fail_summary_once=False,
                           fail_summary_persistent=False,
                           defer_green=False):
        real_write_summary = t3.write_summary
        summary_writes = []
        log_messages = []

        def flaky_write_summary(path, rows):
            summary_writes.append(1)
            if ((fail_summary_once and len(summary_writes) == 1) or
                    fail_summary_persistent):
                raise OSError("injected summary write failure")
            return real_write_summary(path, rows)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "fw.bin"
            image.write_bytes(b"fake-normal-release")
            md5 = hashlib.md5(image.read_bytes()).hexdigest()
            args = self.args(root, image, md5)
            args.defer_green_until_host_log_close = defer_green
            fake_dev = SimpleNamespace(
                _xlcan_v020_pump=mock.Mock(),
                _xlcan_last_op=0x21, _xlcan_last_got=0,
                _xlcan_last_read_timeout=False, _xlcan_last_write_error=None,
                _xlcan_last_error=None, _xlcan_last_reply_op=None,
                _xlcan_last_reply_len=None, _xlcan_desync=False)
            rx_index = [0]
            finish_calls = []

            def fake_send_op(dev, op, payload=b"", **kwargs):
                if op == 0x21:
                    index = rx_index[0]
                    rx_index[0] += 1
                    raw = rx_reply([rx_record(index % 256, index)])
                    dev._xlcan_last_got = len(raw)
                    dev._xlcan_last_read_timeout = False
                    dev._xlcan_last_error = None
                    return raw
                if op == 0x25:
                    return config_reply()
                raise AssertionError("unexpected op %02x" % op)

            def fake_finish(dev, deliver=None):
                finish_calls.append(deliver)
                if not callable(deliver):
                    raise AssertionError("final drain ohne Consumer")
                deliver([])
                return True

            class Proc:
                def poll(self):
                    return 0

                def wait(self, timeout=None):
                    return 0

                def kill(self):
                    pass

            def fake_start(script, port, artifact_dir, name, extra):
                path = artifact_dir / (name + ".log")
                base = dt.datetime(2026, 1, 1, 0, 0, 0)
                lines = ["[00:00:00] Stick-Preflight GRUEN"]
                for index in range(t3.TOTAL_FRAMES):
                    timestamp = (base + dt.timedelta(
                        seconds=index * 0.0057)).strftime("%H:%M:%S")
                    lines.append("[%s] TX %03d: t7A1800A5A5A5A5A5A5A5" %
                                 (timestamp, index + 1))
                lines.append("[00:01:08] Senden fertig: 12000 Frames auf "
                             "0x7A1, Intervall 0.005 s")
                path.write_text("\n".join(lines) + "\n")
                return Proc(), path.open("a"), path

            def fake_pump_run(self, proc, handle, log_path):
                for _index in range(t3.TOTAL_FRAMES):
                    kind, _count = self.poll_once(t3.ACTIVE)
                    if kind != "RECORDS":
                        raise AssertionError("unerwarteter Poll: %s" % kind)
                self.stats.drain_rounds = 1
                handle.close()
                now = time.monotonic()
                return 0, now, now + 60.0

            final_result = (t3.DiagError("bad final", {
                "error": "bad final", "ring_head": 1,
                "ring_tail": 2, "ring_used": 3,
            }) if final_diag_error else diag_values(12000))
            ident_calls = []

            def fake_ident(*args, **kwargs):
                ident_calls.append(1)
                if ident_error and len(ident_calls) > 1:
                    raise RuntimeError("final ident failed")
                return a1.EXPECTED_IDENT

            with mock.patch.object(t3, "EXPECTED_MD5", md5), \
                 mock.patch.object(t3, "verify_prerequisites",
                                   return_value=self.prerequisites(root)), \
                 mock.patch.object(a1, "open_device", return_value=fake_dev), \
                 mock.patch.object(a1, "active_config_value", return_value=1), \
                 mock.patch.object(a1, "ident_with_retries",
                                   side_effect=fake_ident), \
                 mock.patch.object(a1.fwloader, "drain"), \
                 mock.patch.object(a1.fwloader, "query_identity",
                                   return_value="boot"), \
                 mock.patch.object(a1.fwloader, "identity_41"), \
                 mock.patch.object(a1.fwloader, "download"), \
                 mock.patch.object(a1.fwloader, "start"), \
                 mock.patch.object(a1, "drain_for"), \
                 mock.patch.object(a1.wire, "send_op", side_effect=fake_send_op), \
                 mock.patch.object(a1.wire, "_v020_finish_rx", side_effect=fake_finish), \
                 mock.patch.object(a1, "start_oracle",
                                   side_effect=fake_start), \
                 mock.patch.object(t3, "read_diag",
                                   side_effect=[diag_values(0), final_result]), \
                 mock.patch.object(t3.T3Pump, "run", fake_pump_run), \
                 mock.patch.object(t3, "write_summary",
                                   side_effect=flaky_write_summary), \
                 mock.patch.object(t3, "log",
                                   side_effect=log_messages.append), \
                 mock.patch.object(t3.usb.util, "dispose_resources"):
                rc = t3.run(args)

            self.assertEqual(fake_dev._xlcan_v020_pump.ack.call_count,
                             t3.TOTAL_FRAMES)
            self.assertEqual(len(finish_calls), 1)
            self.assertTrue(callable(finish_calls[0]))
            if defer_green:
                self.assertEqual(rc, 0)
                pending = args._t3_pending_green
                with pending["path"].open() as handle:
                    rows = list(csv.DictReader(handle))
                overall = next(row for row in rows
                               if row["check"] == "T3_gesamt")
                self.assertEqual(overall["ok"], "0")
                self.assertTrue(overall["actual"].startswith("ROT"))
                self.assertEqual(pending["final_rows"][-1][2], "GRUEN")
                self.assertEqual(pending["final_rows"][-1][3], 1)
                self.assertFalse(any("T3 URTEIL: GRUEN" in message
                                     for message in log_messages))
                return

            if fail_summary_persistent:
                self.assertEqual(rc, 1)
                self.assertEqual(len(summary_writes), 2)
                self.assertFalse((root / "out/t3.csv").exists())
                self.assertTrue((root / "out/t3_records.csv").is_file())
                self.assertFalse(any("T3 URTEIL: GRUEN" in message
                                     for message in log_messages))
                self.assertTrue(any("T3 URTEIL: ROT" in message
                                    for message in log_messages))
                return

            with (root / "out/t3.csv").open() as handle:
                rows = list(csv.DictReader(handle))
            by_name = {row["check"]: row for row in rows}
            with (root / "out/t3_records.csv").open() as handle:
                records = list(csv.DictReader(handle))
            self.assertEqual(len(records), 12000)
            self.assertTrue((root / "out/t3_diag.json").is_file())
            if fail_summary_once:
                self.assertEqual(rc, 1)
                self.assertEqual(len(summary_writes), 2)
                self.assertEqual(by_name["frame_gate"]["ok"], "1")
                self.assertEqual(by_name["T3_gesamt"]["ok"], "0")
                self.assertEqual(by_name["T3_gesamt"]["actual"], "ROT")
                self.assertEqual(by_name["T3_abort"]["ok"], "0")
                self.assertFalse(any("T3 URTEIL: GRUEN" in message
                                     for message in log_messages))
            elif final_diag_error or ident_error:
                self.assertEqual(rc, 1)
                self.assertEqual(by_name["final_diag"]["ok"], "0")
                self.assertEqual(by_name["host_stop_final_ident"]["ok"],
                                 "0" if ident_error else "1")
                self.assertEqual(by_name["frame_total"]["ok"], "1")
                self.assertEqual(by_name["frame_gate"]["ok"], "1")
                self.assertEqual(by_name["T3_gesamt"]["ok"], "0")
                self.assertNotIn("T3_abort", by_name)
                diag = json.loads((root / "out/t3_diag.json").read_text())
                if final_diag_error:
                    self.assertEqual(diag["final"]["ring_head"], 1)
                    self.assertEqual(diag["final"]["ring_used"], 3)
            else:
                self.assertEqual(rc, 0)
                self.assertTrue(all(row["ok"] == "1" for row in rows), rows)
                self.assertTrue(all(row["order_ok"] == "1" for row in records))


class MainHostLogTests(unittest.TestCase):
    def _fake_run_with_pending_green(self, args):
        # Writing through the real Tee from main(); only the HW measurement is fake.
        print("FAKE RUN: alle Gates erfuellt")
        path = Path(args.artifact_dir) / "t3.csv"
        provisional = [
            ["frame_gate", "alle Frame-Gates", "True", 1],
            ["T3_gesamt", "alle Gates GRUEN",
             "ROT (Hostlog-Abschluss ausstehend)", 0],
        ]
        final = [list(row) for row in provisional]
        final[-1][2] = "GRUEN"
        final[-1][3] = 1
        t3.write_summary(path, provisional)
        args._t3_pending_green = {
            "path": path, "final_rows": final,
            "provisional_rows": provisional,
        }
        return 0

    def _image(self, root):
        image = root / "fw.bin"
        image.write_bytes(b"fake")
        return image

    def test_main_publishes_green_only_after_real_host_log_close(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "attempt1"
            with mock.patch.object(t3, "run",
                                   side_effect=self._fake_run_with_pending_green):
                with contextlib.redirect_stdout(io.StringIO()), \
                     contextlib.redirect_stderr(io.StringIO()):
                    rc = t3.main([str(self._image(root)),
                                  "--artifact-dir", str(out)])
            self.assertEqual(rc, 0)
            with (out / "t3.csv").open() as handle:
                rows = list(csv.DictReader(handle))
            overall = next(row for row in rows if row["check"] == "T3_gesamt")
            self.assertEqual((overall["actual"], overall["ok"]),
                             ("GRUEN", "1"))
            host_text = (out / "host.log").read_text()
            self.assertIn("FAKE RUN", host_text)
            self.assertNotIn("T3 URTEIL: GRUEN", host_text)

    def test_main_honors_nonzero_run_rc_with_pending_green(self):
        def run_with_handled_failure(args):
            self._fake_run_with_pending_green(args)
            return 1

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "attempt1"
            with mock.patch.object(t3, "run", side_effect=run_with_handled_failure):
                with contextlib.redirect_stdout(io.StringIO()), \
                     contextlib.redirect_stderr(io.StringIO()):
                    rc = t3.main([str(self._image(root)),
                                  "--artifact-dir", str(out)])
            self.assertEqual(rc, 1)
            with (out / "t3.csv").open() as handle:
                rows = list(csv.DictReader(handle))
            by_name = {row["check"]: row for row in rows}
            self.assertEqual(by_name["T3_gesamt"]["ok"], "0")
            self.assertTrue(by_name["T3_gesamt"]["actual"].startswith("ROT"))
            self.assertIn("RC=1", by_name["T3_abort"]["actual"])

    def test_main_host_log_flush_and_close_failures_stay_rot(self):
        real_open = Path.open
        for failure_kind in ("flush", "close"):
            with self.subTest(failure_kind=failure_kind), \
                 tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                out = root / "attempt1"

                class FaultyHostLog:
                    def __init__(self, handle):
                        self.handle = handle

                    def write(self, data):
                        return self.handle.write(data)

                    def flush(self):
                        if failure_kind == "flush":
                            raise OSError("injected host flush failure")
                        return self.handle.flush()

                    def fileno(self):
                        return self.handle.fileno()

                    def close(self):
                        self.handle.close()
                        if failure_kind == "close":
                            raise OSError("injected host close failure")

                def fake_open(path, *args, **kwargs):
                    handle = real_open(path, *args, **kwargs)
                    if Path(path).name == "host.log":
                        return FaultyHostLog(handle)
                    return handle

                with mock.patch.object(t3.Path, "open", new=fake_open), \
                     mock.patch.object(t3, "run",
                                       side_effect=self._fake_run_with_pending_green):
                    with contextlib.redirect_stdout(io.StringIO()), \
                         contextlib.redirect_stderr(io.StringIO()):
                        rc = t3.main([str(self._image(root)),
                                      "--artifact-dir", str(out)])
                self.assertEqual(rc, 1)
                with (out / "t3.csv").open() as handle:
                    rows = list(csv.DictReader(handle))
                by_name = {row["check"]: row for row in rows}
                self.assertEqual(by_name["T3_gesamt"]["ok"], "0")
                self.assertTrue(by_name["T3_gesamt"]["actual"].startswith("ROT"))
                self.assertEqual(by_name["T3_abort"]["ok"], "0")
                self.assertNotIn("T3 URTEIL: GRUEN",
                                 (out / "host.log").read_text())

    def test_main_final_green_publish_failure_leaves_rot(self):
        real_write_summary = t3.write_summary
        calls = []

        def fail_second_write(path, rows):
            calls.append(1)
            if len(calls) == 2:
                raise OSError("injected final publish failure")
            return real_write_summary(path, rows)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            out = root / "attempt1"
            with mock.patch.object(t3, "run",
                                   side_effect=self._fake_run_with_pending_green), \
                 mock.patch.object(t3, "write_summary",
                                   side_effect=fail_second_write):
                with contextlib.redirect_stdout(io.StringIO()), \
                     contextlib.redirect_stderr(io.StringIO()):
                    rc = t3.main([str(self._image(root)),
                                  "--artifact-dir", str(out)])
            self.assertEqual(rc, 1)
            self.assertEqual(len(calls), 3)
            with (out / "t3.csv").open() as handle:
                rows = list(csv.DictReader(handle))
            by_name = {row["check"]: row for row in rows}
            self.assertEqual(by_name["T3_gesamt"]["ok"], "0")
            self.assertTrue(by_name["T3_gesamt"]["actual"].startswith("ROT"))
            self.assertEqual(by_name["T3_abort"]["ok"], "0")


if __name__ == "__main__":
    unittest.main()
