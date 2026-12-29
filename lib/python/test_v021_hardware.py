#!/usr/bin/env python3
"""Offline tests for the preregistered v0.21 LED hardware runner."""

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
import v021_hardware as hw


def message(seq):
    return can.Message(
        timestamp=1.0, arbitration_id=hw.ORACLE_ID,
        is_extended_id=False, is_remote_frame=False, dlc=8,
        data=bytes([seq & 0xFF]) + b"\xA5" * 7,
        is_fd=False, is_rx=True, channel=0)


def diag(rx=0, tx=0, head=0, tail=0, used=0,
         err=0, busoff=0, txerr=0, rxerr=0):
    return {
        "rx_count": rx, "tx_count": tx, "err": err, "busoff_count": busoff,
        "overrun_count": 0, "fw_state": 4, "ring_head": head,
        "ring_tail": tail, "ring_used": used, "txerr": txerr, "rxerr": rxerr,
        "last_tx_rc": 0 if tx else -1000,
    }


class FakeBus:
    def __init__(self, baseline, final):
        self.baseline = baseline
        self.last_diag = final
        self.last_ident = ci.EXPECTED_IDENT
        self.late_messages = ()
        self.stats = {"transport_errors": 0, "timeout_events": 0}
        self.sent = []
        self.closed = False

    def read_diag(self):
        return self.baseline

    def send(self, msg):
        self.sent.append(msg)

    def shutdown(self):
        self.closed = True


class V021HardwareTests(unittest.TestCase):
    def test_visual_answers_are_logged_and_fail_closed(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            with mock.patch("sys.stdin", io.StringIO("ja\n")):
                self.assertTrue(hw.visual_ask(root, "RX", "RX sichtbar?"))
            with mock.patch("sys.stdin", io.StringIO("nein\n")):
                self.assertFalse(hw.visual_ask(root, "ERR", "ERR dunkel?"))
            with mock.patch("sys.stdin", io.StringIO("unbeobachtet\n")):
                self.assertIsNone(hw.visual_ask(root, "TX", "TX sichtbar?"))
            for answer in ("", "ja\n"):
                with self.subTest(answer=answer):
                    with mock.patch("sys.stdin", io.StringIO(answer)):
                        with self.assertRaises(RuntimeError):
                            hw.visual_arm(root, "BAD_ARM", "Enter")
            with mock.patch("sys.stdin", io.StringIO("\n")):
                hw.visual_arm(root, "ARMED", "Enter")
            text = (root / "visual-confirmation.log").read_text()
            self.assertIn("RX=ja # RX sichtbar?", text)
            self.assertIn("ERR=nein # ERR dunkel?", text)
            self.assertIn("TX=unbeobachtet # TX sichtbar?", text)
            self.assertNotIn("TX=nein", text)
            self.assertNotIn("BAD_ARM=ENTER", text)
            self.assertEqual(text.count("ARMED=ENTER"), 1)

    def test_prerequisites_nonce_and_pins(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            attempt = root / "d3d4" / "attempt1"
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
                "V021_STROMZYKLUS_BESTAETIGT=yes\n"
                "ORAKEL_BEREIT=/dev/ttyUSB0\n"
                f"V021_NONCE={nonce}\n"
                "V021_MODE=d3d4\n"
                "V021_ATTEMPT=attempt1\n"
                f"V021_PIN_SHA256={pin_hash}\n"
                f"FW_MD5={ci.EXPECTED_MD5}\n"
                f"timestamp_utc={timestamp}\n")
            args = SimpleNamespace(artifact_dir=attempt,
                                   oracle_port="/dev/ttyUSB0", mode="d3d4",
                                   image=ci.DEFAULT_IMAGE)
            with mock.patch.dict(os.environ, {"V021_CONFIRMATION_NONCE": nonce}):
                image_md5, actual_pin_hash = hw.verify_prerequisites(args)
            self.assertEqual(image_md5, ci.EXPECTED_MD5)
            self.assertEqual(actual_pin_hash, pin_hash)
            self.assertTrue((attempt / "user-confirmation.log").exists())
            with mock.patch.dict(os.environ, {"V021_CONFIRMATION_NONCE": "0" * 32}):
                with self.assertRaises(RuntimeError):
                    hw.verify_prerequisites(args)

    def test_default_paths_and_ring_semantics(self):
        self.assertEqual(hw.parse_args(["d3d4"]).artifact_dir,
                         hw.ARTIFACT_ROOT / "d3d4" / "attempt1")
        self.assertEqual(hw.parse_args(["soak"]).artifact_dir,
                         hw.ARTIFACT_ROOT / "soak" / "attempt1")
        self.assertEqual(hw.parse_args(["err-auto"]).artifact_dir,
                         hw.ARTIFACT_ROOT / "err-auto" / "attempt1")
        self.assertTrue(hw.final_ok(diag(50, 1, 2, 2, 0), rx=50, tx=1))
        for head, tail, used in ((2, 3, 0), (2, 2, 1), (16, 16, 0), (-1, -1, 0)):
            with self.subTest(head=head, tail=tail, used=used):
                self.assertFalse(hw.final_ok(diag(50, 1, head, tail, used),
                                             rx=50, tx=1))

    def run_d3d4(self, root, answers, complete=True,
                 listen_marker=True, oracle_rc=None):
        args = SimpleNamespace(artifact_dir=root)
        bus = FakeBus(diag(), diag())
        rows = []
        stats = hw.RxStats(50)
        proc = mock.Mock()
        proc.poll.return_value = oracle_rc

        def start(_args, name, _extra):
            path = root / (name + ".log")
            path.write_text("")
            return proc, io.StringIO(), path

        def recv(_bus, _proc, log_path, rx_stats, *, timeout_s, tail_s, ready=None):
            del timeout_s, tail_s
            if rx_stats.phase == "D3":
                if complete:
                    for index in range(50):
                        rx_stats.add(message(index))
                bus.last_diag = diag(len(rx_stats.records), 0, 2, 2, 0)
                return 0
            log_path.write_text("Stick-Preflight GRUEN\n" +
                                ("Listen 5.0 s, erwarte 1x 't1234DEADBEEF'\n"
                                 if listen_marker else ""))
            if ready is not None:
                ready(0.0)
                ready(2.0)
            bus.last_diag = diag(50, 1, 2, 2, 0)
            with log_path.open("a") as handle:
                handle.write("ORAKEL-URTEIL: GRUEN (Treffer=1, erwartet 1; Hintergrund=0)\n")
            return 0

        with mock.patch.object(hw, "verify_prerequisites", return_value=("md5", "pin")), \
             mock.patch.object(hw, "open_bus", return_value=bus), \
             mock.patch.object(hw, "start_oracle", side_effect=start) as start_mock, \
             mock.patch.object(hw, "recv_oracle", side_effect=recv), \
             mock.patch.object(hw, "visual_note"), \
             mock.patch.object(hw, "visual_arm") as arm_mock, \
             mock.patch.object(hw, "visual_ask", side_effect=answers):
            order = mock.Mock()
            order.attach_mock(arm_mock, "arm")
            order.attach_mock(start_mock, "start")
            bus.send = mock.Mock(wraps=bus.send)
            order.attach_mock(bus.send, "send")
            ok = hw.run_d3d4(args, rows, stats)
        return ok, rows, start_mock, bus, order

    def test_d3d4_all_transport_and_visual_gates_green(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, bus, order = self.run_d3d4(Path(temporary), [True, True, True, True])
            self.assertTrue(ok)
            self.assertTrue(all(row[3] for row in rows))
            self.assertEqual(start.call_count, 2)
            self.assertEqual(start.call_args_list[1].args[2],
                             ["--listen", "5", "--expect", hw.D4_SLCAN])
            self.assertEqual([call[0] for call in order.mock_calls[:2]], ["arm", "start"])
            self.assertEqual(order.mock_calls[0].args[1], "D3_READY")
            calls = order.mock_calls
            d4_arm = next(i for i, call in enumerate(calls)
                          if call[0] == "arm" and call.args[1] == "D4_ARMED")
            d4_start = next(i for i, call in enumerate(calls)
                            if call[0] == "start" and call.args[1] == "d4_oracle")
            send = next(i for i, call in enumerate(calls) if call[0] == "send")
            self.assertLess(d4_arm, d4_start)
            self.assertLess(d4_start, send)
            self.assertEqual(len(bus.sent), 1)
            self.assertTrue(bus.closed)

    def test_d4_missing_listen_marker_never_sends(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, bus, _order = self.run_d3d4(
                Path(temporary), [True, True, True, True], listen_marker=False)
            self.assertFalse(ok)
            self.assertEqual(bus.sent, [])
            self.assertTrue(any(row[0] == "D4_tx_sent" and row[3] == 0
                                for row in rows))

    def test_d4_oracle_exit_before_send_never_sends(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, bus, _order = self.run_d3d4(
                Path(temporary), [True, True, True, True], oracle_rc=1)
            self.assertFalse(ok)
            self.assertEqual(bus.sent, [])
            self.assertTrue(any(row[0] == "run_abort" and
                                "oracle exited before TX" in row[2] for row in rows))

    def test_d3_visual_baseline_rot_prevents_d3(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, _rows, start, _bus, _order = self.run_d3d4(
                Path(temporary), [False])
            self.assertFalse(ok)
            start.assert_not_called()

    def test_d3_visual_rot_prevents_d4(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, _bus, _arm = self.run_d3d4(Path(temporary), [True, True, False])
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 1)
            self.assertTrue(any(row[0] == "visual_D3_ERR_DARK" and row[3] == 0
                                for row in rows))
            final = next(row for row in rows if row[0] == "final_diag")
            self.assertEqual(final[1], "rx=50 tx=0 err=0 ring leer(h=t,used=0)")
            self.assertEqual(final[3], 1)

    def test_d3_unobserved_is_invalid_and_prevents_d4(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, _bus, _arm = self.run_d3d4(Path(temporary), [True, True, None])
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 1)
            visual = next(row for row in rows if row[0] == "visual_D3_ERR_DARK")
            self.assertIsNone(visual[2])
            self.assertEqual(visual[3], 0)
            final = next(row for row in rows if row[0] == "final_diag")
            self.assertEqual(final[3], 1)

    def test_d4_visual_rot_is_not_green(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, _bus, _arm = self.run_d3d4(
                Path(temporary), [True, True, True, False])
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 2)
            self.assertTrue(any(row[0] == "visual_D4_TX" and row[3] == 0
                                for row in rows))

    def test_d3_transport_rot_prevents_d4(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, _rows, start, _bus, _arm = self.run_d3d4(
                Path(temporary), [True, True, True], complete=False)
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 1)

    def run_err(self, root, visual=True, evidence=True, baseline=None,
                baseline_visual=True, error_diag=None, final_diag="same",
                cleanup_error=None, recv_impl=None, restore_close_error=None):
        args = SimpleNamespace(artifact_dir=root)
        if error_diag is None:
            error_diag = diag(rxerr=8) if evidence else diag()
        if final_diag == "same":
            final_diag = error_diag
        bus = FakeBus(baseline or diag(), final_diag)
        bus.read_diag = mock.Mock(side_effect=[bus.baseline, error_diag])
        bus.shutdown = mock.Mock(wraps=bus.shutdown)
        rows = []
        stats = hw.RxStats(0)
        proc = mock.Mock()
        recv_mock = mock.Mock(return_value=0)
        if recv_impl is not None:
            recv_mock.side_effect = recv_impl
        arm_mock = mock.Mock()
        if cleanup_error is not None:
            def arm(_root, field, _text):
                if field == "ERR_CLEANUP":
                    raise cleanup_error
            arm_mock.side_effect = arm
        visual_mock = mock.Mock(side_effect=[baseline_visual, visual])

        def start(_args, name, _extra):
            path = root / (name + ".log")
            path.write_text("")
            handle = io.StringIO()
            if name == "err_restore_oracle" and restore_close_error is not None:
                handle = mock.Mock()
                handle.close.side_effect = restore_close_error
            return proc, handle, path

        order = mock.Mock()
        with mock.patch.object(hw, "verify_prerequisites", return_value=("md5", "pin")), \
             mock.patch.object(hw, "open_bus", return_value=bus), \
             mock.patch.object(hw, "start_oracle", side_effect=start) as start_mock, \
             mock.patch.object(hw, "recv_oracle", new=recv_mock), \
             mock.patch.object(hw, "visual_note"), \
             mock.patch.object(hw, "visual_arm", new=arm_mock), \
             mock.patch.object(hw, "visual_ask", new=visual_mock):
            order.attach_mock(start_mock, "start")
            order.attach_mock(recv_mock, "recv")
            order.attach_mock(arm_mock, "arm")
            order.attach_mock(visual_mock, "visual")
            order.attach_mock(bus.read_diag, "diag")
            order.attach_mock(bus.shutdown, "shutdown")
            ok = hw.run_err(args, rows, stats)
        bus.test_stats = stats
        bus.test_recv = recv_mock
        bus.test_arm = arm_mock
        bus.test_visual = visual_mock
        bus.test_order = order
        return ok, rows, start_mock, bus

    def test_err_auto_green_requires_matching_visual_and_diag(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, bus = self.run_err(Path(temporary))
            self.assertTrue(ok)
            self.assertTrue(all(row[3] for row in rows))
            self.assertEqual(start.call_count, 2)
            self.assertEqual(start.call_args_list[0].args[1], "err_oracle")
            self.assertEqual(start.call_args_list[0].args[2], ["--scode", "S8", "--send", "1"])
            self.assertEqual(start.call_args_list[1].args[1], "err_restore_oracle")
            self.assertEqual(start.call_args_list[1].args[2],
                             ["--scode", "S6", "--listen", "0.2"])
            self.assertEqual(bus.test_recv.call_count, 2)
            self.assertEqual(bus.test_recv.call_args_list[0].kwargs["tail_s"], 1.0)
            self.assertEqual(bus.test_recv.call_args_list[1].kwargs["timeout_s"], 30)
            self.assertEqual(bus.sent, [])
            self.assertTrue(bus.closed)
            self.assertTrue(any(row[0] == "ERR_diag_evidence" and row[3] == 1
                                for row in rows))
            self.assertTrue(any(row[0] == "ERR_cleanup" and row[3] == 1
                                for row in rows))

    def test_err_auto_visual_rot_or_unobserved_is_not_green(self):
        for answer in (False, None):
            with self.subTest(answer=answer), tempfile.TemporaryDirectory() as temporary:
                ok, rows, _start, _bus = self.run_err(Path(temporary), visual=answer)
                self.assertFalse(ok)
                self.assertTrue(any(row[0] == "visual_ERR" and row[3] == 0
                                    for row in rows))

    def test_err_auto_visual_yes_without_fw_evidence_is_rot(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, _bus = self.run_err(Path(temporary), evidence=False)
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "ERR_diag_evidence" and row[3] == 0
                                for row in rows))

    def test_err_auto_dirty_baseline_prevents_oracle(self):
        dirty = (diag(err=1), diag(tx=1), diag(txerr=8), diag(rxerr=8),
                 diag(busoff=1))
        for baseline in dirty:
            with self.subTest(baseline=baseline), tempfile.TemporaryDirectory() as temporary:
                ok, _rows, start, _bus = self.run_err(
                    Path(temporary), baseline=baseline)
                self.assertFalse(ok)
                start.assert_not_called()

    def test_err_auto_visual_baseline_rot_prevents_oracle(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, _rows, start, _bus = self.run_err(
                Path(temporary), baseline_visual=False)
            self.assertFalse(ok)
            start.assert_not_called()

    def test_err_auto_passive_or_busoff_is_safety_rot(self):
        for error_diag in (diag(err=1, rxerr=128), diag(busoff=1), diag(txerr=128)):
            with self.subTest(error_diag=error_diag), tempfile.TemporaryDirectory() as temporary:
                ok, rows, _start, _bus = self.run_err(
                    Path(temporary), error_diag=error_diag)
                self.assertFalse(ok)
                self.assertTrue(any(row[0] == "ERR_safety" and row[3] == 0
                                    for row in rows))

    def test_err_auto_any_dut_tx_is_rot(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, bus = self.run_err(
                Path(temporary), error_diag=diag(tx=1, rxerr=8))
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "ERR_no_dut_tx" and row[3] == 0
                                for row in rows))
            self.assertEqual(bus.sent, [])

    def test_err_auto_restore_failure_is_rot(self):
        calls = [0]

        def recv(_bus, _proc, _path, _stats, **_kwargs):
            calls[0] += 1
            if calls[0] == 2:
                raise RuntimeError("S6 restore failed")
            return 0

        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, start, bus = self.run_err(Path(temporary), recv_impl=recv)
            self.assertFalse(ok)
            self.assertEqual(start.call_count, 2)
            self.assertEqual(bus.test_recv.call_count, 2)
            self.assertTrue(any(row[0] == "ERR_oracle_restore" and row[3] == 0
                                for row in rows))
            self.assertEqual(bus.test_visual.call_count, 1)
            self.assertEqual(bus.read_diag.call_count, 1)
            self.assertTrue(bus.closed)
            self.assertTrue(any(row[0] == "ERR_cleanup" and row[3] == 1
                                for row in rows))

    def test_err_auto_restore_close_error_after_rc0_is_rot_and_aborts(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, bus = self.run_err(
                Path(temporary),
                restore_close_error=RuntimeError("restore log close failed"))
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "ERR_oracle_restore" and row[3] == 0
                                for row in rows))
            self.assertEqual(bus.test_visual.call_count, 1)
            self.assertEqual(bus.read_diag.call_count, 1)
            self.assertTrue(bus.closed)

    def test_err_auto_final_degradation_or_missing_diag_is_rot(self):
        for final_diag in (diag(err=1, rxerr=128), diag(busoff=1), None):
            with self.subTest(final_diag=final_diag), tempfile.TemporaryDirectory() as temporary:
                ok, rows, _start, _bus = self.run_err(
                    Path(temporary), final_diag=final_diag)
                self.assertFalse(ok)
                self.assertTrue(any(row[0] == "final_diag" and row[3] == 0
                                    for row in rows))

    def test_err_auto_cleanup_confirmation_is_mandatory(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _start, _bus = self.run_err(
                Path(temporary), cleanup_error=RuntimeError("cleanup not confirmed"))
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "ERR_cleanup" and row[3] == 0
                                for row in rows))

    def test_err_auto_record_phases_and_visual_before_post_diag(self):
        def recv(_bus, _proc, _path, stats, **_kwargs):
            stats.add(message(0))
            return 0

        with tempfile.TemporaryDirectory() as temporary:
            ok, _rows, _start, bus = self.run_err(
                Path(temporary), recv_impl=recv)
            self.assertTrue(ok)
            self.assertEqual([record["phase"] for record in bus.test_stats.records],
                             ["ERR", "ERR_CLEANUP"])
            calls = bus.test_order.mock_calls
            visual = next(i for i, call in enumerate(calls)
                          if call[0] == "visual" and call.args[1] == "ERR_SICHTBAR")
            diag_calls = [i for i, call in enumerate(calls) if call[0] == "diag"]
            self.assertGreater(diag_calls[-1], visual)
            shutdown = next(i for i, call in enumerate(calls) if call[0] == "shutdown")
            cleanup = next(i for i, call in enumerate(calls)
                           if call[0] == "arm" and call.args[1] == "ERR_CLEANUP")
            self.assertLess(shutdown, cleanup)

    def test_diag_error_evidence_covers_each_counter_delta(self):
        baseline = diag()
        for kwargs in ({"err": 1}, {"busoff": 1}, {"txerr": 1}, {"rxerr": 1}):
            with self.subTest(kwargs=kwargs):
                self.assertTrue(hw.diag_error_evidence(diag(**kwargs), baseline))
        self.assertFalse(hw.diag_error_evidence(diag(), baseline))
        self.assertFalse(hw.diag_error_evidence(None, baseline))
        self.assertFalse(hw.diag_error_evidence(diag(rxerr=8), diag(rxerr=8)))

    def run_soak(self, root, answers, complete=True):
        args = SimpleNamespace(artifact_dir=root)
        bus = FakeBus(diag(), diag())
        rows = []
        stats = hw.RxStats(2000)
        proc = mock.Mock()
        log_path = root / "soak_oracle.log"
        log_path.write_text("")

        def recv(_bus, _proc, _log_path, rx_stats, **_kwargs):
            if complete:
                for index in range(2000):
                    rx_stats.add(message(index))
            bus.last_diag = diag(len(rx_stats.records), 0, 0, 0, 0)
            return 0

        with mock.patch.object(hw, "verify_prerequisites", return_value=("md5", "pin")), \
             mock.patch.object(hw, "open_bus", return_value=bus), \
             mock.patch.object(hw, "start_oracle",
                               return_value=(proc, io.StringIO(), log_path)) as start_mock, \
             mock.patch.object(hw, "recv_oracle", side_effect=recv), \
             mock.patch.object(hw, "visual_note"), \
             mock.patch.object(hw, "visual_arm") as arm_mock, \
             mock.patch.object(hw, "visual_ask", side_effect=answers):
            order = mock.Mock()
            order.attach_mock(arm_mock, "arm")
            order.attach_mock(start_mock, "start")
            ok = hw.run_soak(args, rows, stats)
        return ok, rows, bus, order

    def test_soak_all_transport_and_visual_gates_green(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, bus, order = self.run_soak(Path(temporary), [True, True, True])
            self.assertTrue(ok)
            self.assertTrue(all(row[3] for row in rows))
            self.assertEqual([call[0] for call in order.mock_calls[:2]], ["arm", "start"])
            self.assertEqual(order.mock_calls[0].args[1], "SOAK_READY")
            self.assertTrue(bus.closed)

    def test_soak_visual_rot_is_not_green(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _bus, _arm = self.run_soak(Path(temporary), [True, True, False])
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "visual_SOAK_ERR_DARK" and row[3] == 0
                                for row in rows))
            final = next(row for row in rows if row[0] == "final_diag")
            self.assertEqual(final[3], 1)

    def test_soak_missing_frames_are_rot_even_with_visual_yes(self):
        with tempfile.TemporaryDirectory() as temporary:
            ok, rows, _bus, _arm = self.run_soak(
                Path(temporary), [True, True, True], complete=False)
            self.assertFalse(ok)
            self.assertTrue(any(row[0] == "frame_total" and row[3] == 0
                                for row in rows))

    def test_runner_uses_public_recv_and_manifest(self):
        source = Path(hw.__file__).read_text()
        self.assertIn("bus.recv(timeout=0.1)", source)
        self.assertNotIn("poll_once", source)
        self.assertNotIn("PeekAckPump", source)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "host.log").write_text("host\n")
            hw.write_manifest(root)
            self.assertIn("host.log", (root / "SHA256SUMS").read_text())


if __name__ == "__main__":
    unittest.main(verbosity=2)
