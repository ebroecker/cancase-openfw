#!/usr/bin/env python3
"""Offline tests for the separate preregistered v0.19c attempt2 runner."""

import datetime as dt
import hashlib
import io
import os
from pathlib import Path
import tempfile
import unittest
from types import SimpleNamespace
from unittest import mock

import can

import cancase_interface as ci
import v019c_hardware as attempt1_runner
import v019c_hardware_attempt2 as hw


def message(seq):
    return can.Message(
        timestamp=1.0,
        arbitration_id=hw.ORACLE_ID,
        is_extended_id=False,
        is_remote_frame=False,
        dlc=8,
        data=bytes([seq & 0xFF]) + b"\xA5" * 7,
        is_fd=False,
        is_rx=True,
        channel=0,
    )


def diag(rx=0, tx=0):
    return {
        "rx_count": rx,
        "tx_count": tx,
        "err": 0,
        "busoff_count": 0,
        "overrun_count": 0,
        "fw_state": 4,
        "ring_head": 0,
        "ring_tail": 0,
        "ring_used": 0,
        "txerr": 0,
        "rxerr": 0,
        "last_tx_rc": 0 if tx else -1000,
    }


class FakeBus:
    def __init__(self, baseline):
        self.baseline = baseline
        self.last_diag = diag(rx=50, tx=1)
        self.last_ident = ci.EXPECTED_IDENT
        self.late_messages = ()
        self.stats = {"transport_errors": 0, "timeout_events": 0}
        self.closed = False

    def read_diag(self):
        return self.baseline

    def shutdown(self):
        self.closed = True


class Attempt2HardwareHelperTests(unittest.TestCase):
    def test_seq_counting_50_and_2000(self):
        for total in (50, 2000):
            with self.subTest(total=total):
                stats = hw.RxStats(total)
                for index in range(total):
                    stats.add(message(index))
                self.assertEqual(len(stats.records), total)
                self.assertEqual(stats.missing(), 0)
                self.assertEqual(stats.duplicates(), 0)
                self.assertEqual(stats.order_errors, 0)
                self.assertEqual(stats.unexpected, 0)

    def test_missing_duplicate_order_and_unexpected_are_visible(self):
        stats = hw.RxStats(50)
        stats.add(message(1))  # expected seq 0 => order error
        stats.add(message(1))
        stats.add(message(1))  # seq 1 expected three times => duplicate
        self.assertEqual(stats.order_errors, 2)
        self.assertEqual(stats.duplicates(), 2)
        self.assertGreater(stats.missing(), 0)
        unexpected = message(0)
        unexpected.arbitration_id = 0x123
        stats.add(unexpected)
        self.assertEqual(stats.unexpected, 1)

    def test_verdict_and_final_diag(self):
        text = "ORAKEL-URTEIL: GRUEN (Treffer=1, erwartet 1; Hintergrund=0)"
        self.assertEqual(hw.parse_oracle_verdict(text),
                         {"verdict": "GRUEN", "hits": 1, "background": 0})
        self.assertTrue(hw.baseline_ok(diag()))
        self.assertTrue(hw.final_ok(diag(rx=50, tx=1), rx=50, tx=1))
        self.assertTrue(hw.final_ok(diag(rx=2000, tx=0), rx=2000, tx=0))
        bad = diag(rx=49, tx=1)
        self.assertFalse(hw.final_ok(bad, rx=50, tx=1))

    def test_semantic_empty_ring_is_new_package_only(self):
        observed = diag(rx=50, tx=1)
        observed["ring_head"] = 2
        observed["ring_tail"] = 2
        self.assertTrue(hw.ring_empty(observed))
        self.assertTrue(hw.final_ok(observed, rx=50, tx=1))
        # The pinned attempt1 rule remains strict and its verdict is untouched.
        self.assertFalse(attempt1_runner.final_ok(observed, rx=50, tx=1))

        for head, tail, used in ((2, 3, 0), (2, 2, 1), (16, 16, 0), (-1, -1, 0)):
            with self.subTest(head=head, tail=tail, used=used):
                bad = dict(observed, ring_head=head, ring_tail=tail, ring_used=used)
                self.assertFalse(hw.ring_empty(bad))
                self.assertFalse(hw.final_ok(bad, rx=50, tx=1))

    def test_prerequisites_nonce_and_pins(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            attempt = root / "d3d4" / "attempt2"
            attempt.mkdir(parents=True)
            lines = []
            for relpath in hw.PIN_RELPATHS:
                digest = hashlib.sha256((hw.REPO_ROOT / relpath).read_bytes()).hexdigest()
                lines.append(f"{digest}  {relpath}")
            pin = root / "script-pins.txt"
            pin.write_text("\n".join(lines) + "\n")
            pin_hash = hashlib.sha256(pin.read_bytes()).hexdigest()
            nonce = "0123456789abcdeffedcba9876543210"
            timestamp = dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
            hw.confirmation_path(attempt).write_text(
                "V019C_STROMZYKLUS_BESTAETIGT=yes\n"
                "ORAKEL_BEREIT=/dev/ttyUSB0\n"
                f"V019C_NONCE={nonce}\n"
                "V019C_MODE=d3d4\n"
                "V019C_ATTEMPT=attempt2\n"
                f"V019C_PIN_SHA256={pin_hash}\n"
                f"FW_MD5={ci.EXPECTED_MD5}\n"
                f"timestamp_utc={timestamp}\n"
            )
            args = SimpleNamespace(
                artifact_dir=attempt,
                oracle_port="/dev/ttyUSB0",
                mode="d3d4",
                image=ci.DEFAULT_IMAGE,
            )
            with mock.patch.dict(os.environ, {"V019C_CONFIRMATION_NONCE": nonce}):
                image_md5, actual_pin_hash = hw.verify_prerequisites(args)
            self.assertEqual(image_md5, ci.EXPECTED_MD5)
            self.assertEqual(actual_pin_hash, pin_hash)
            self.assertTrue((attempt / "script-pins.txt").exists())
            self.assertTrue((attempt / "user-confirmation.log").exists())
            with mock.patch.dict(os.environ, {"V019C_CONFIRMATION_NONCE": "0" * 32}):
                with self.assertRaises(RuntimeError):
                    hw.verify_prerequisites(args)

    def test_baseline_rot_prevents_oracle_start(self):
        with tempfile.TemporaryDirectory() as temporary:
            args = SimpleNamespace(artifact_dir=Path(temporary))
            bus = FakeBus(diag(rx=1, tx=0))
            rows = []
            with mock.patch.object(hw, "verify_prerequisites", return_value=("md5", "pin")), \
                 mock.patch.object(hw, "open_bus", return_value=bus), \
                 mock.patch.object(hw, "start_oracle") as start:
                ok = hw.run_d3d4(args, rows, hw.RxStats(50))
            self.assertFalse(ok)
            start.assert_not_called()
            self.assertTrue(bus.closed)

    def test_d3_rot_prevents_d4(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            args = SimpleNamespace(artifact_dir=root)
            bus = FakeBus(diag())
            rows = []
            proc = mock.Mock()
            handle = io.StringIO()
            log_path = root / "d3.log"
            log_path.write_text("")
            with mock.patch.object(hw, "verify_prerequisites", return_value=("md5", "pin")), \
                 mock.patch.object(hw, "open_bus", return_value=bus), \
                 mock.patch.object(hw, "start_oracle",
                                   return_value=(proc, handle, log_path)) as start, \
                 mock.patch.object(hw, "recv_oracle", return_value=0):
                ok = hw.run_d3d4(args, rows, hw.RxStats(50))
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 1)  # D3 only, never D4
            self.assertTrue(any(row[0] == "run_abort" for row in rows))

    def test_manifest_covers_every_artifact_and_excludes_itself(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "host.log").write_text("host\n")
            (root / "summary.csv").write_text("check,ok\nclose,1\n")
            (root / "run-status.txt").write_text("verdict=GRUEN\n")
            hw.write_manifest(root)
            lines = (root / "SHA256SUMS").read_text().splitlines()
            listed = {line.split(None, 1)[1].strip(): line.split(None, 1)[0]
                      for line in lines}
            self.assertEqual(set(listed),
                             {"host.log", "summary.csv", "run-status.txt"})
            for name, digest in listed.items():
                self.assertEqual(digest, hashlib.sha256((root / name).read_bytes()).hexdigest())
            self.assertFalse((root / "SHA256SUMS.tmp").exists())

    def test_default_artifact_path_is_separate_attempt2(self):
        args = hw.parse_args(["d3d4"])
        self.assertEqual(args.artifact_dir,
                         hw.REPO_ROOT / "artifacts/v0.19c-python-can-attempt2/d3d4/attempt2")

    def test_runner_uses_public_recv_not_private_pump(self):
        source = Path(hw.__file__).read_text()
        self.assertIn("bus.recv(timeout=0.1)", source)
        self.assertNotIn("poll_once", source)
        self.assertNotIn("PeekAckPump", source)


if __name__ == "__main__":
    unittest.main(verbosity=2)
