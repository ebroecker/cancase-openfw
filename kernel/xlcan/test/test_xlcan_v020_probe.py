#!/usr/bin/env python3
"""Offline integration tests for xlcan_probe.py's OP21 v0.20 path."""

import struct
import sys
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "lib" / "python"))
sys.path.insert(0, str(ROOT / "kernel" / "xlcan" / "test"))

import v020_peek_ack as v020
from test_v020_peek_ack import FakeFirmware, record, record_seq
import xlcan_probe as probe


class FakeDev:
    def __init__(self, fw):
        self.fw = fw

    def write(self, _ep, cmd, _timeout_ms):
        self.fw.write(cmd)
        return len(cmd)

    def read(self, _ep, _cap, timeout_ms):
        return self.fw.read(timeout_ms)


class ProbeIntegrationTests(unittest.TestCase):
    def setUp(self):
        self.fw = FakeFirmware()
        self.dev = FakeDev(self.fw)

    def test_op21_uses_new_header_offsets_and_ack(self):
        self.fw.add(42)
        first = probe.send_op(self.dev, 0x21, read_timeout_ms=30)
        self.assertIsNotNone(first)
        self.assertEqual(struct.unpack_from("<H", first, 0)[0], 0x00A1)
        self.assertEqual(first[8], 1)
        self.assertEqual(record_seq(first[9:29]), 42)
        self.assertEqual(len(self.fw.writes[0]), 17)
        probe.ack_rx(self.dev, first)

        second = probe.send_op(self.dev, 0x21, read_timeout_ms=30)
        self.assertEqual(second[8], 0)
        self.assertEqual(len(second), 9)
        self.assertEqual(self.fw.ack_ids(), [0, 1])
        self.assertEqual(len(self.fw.ring), 0)

    def test_got_zero_is_not_idle_and_retries_with_fresh_ids(self):
        self.fw.drop_out = lambda _index: True
        reply = probe.send_op(self.dev, 0x21, read_timeout_ms=30)
        self.assertIsNone(reply)
        self.assertFalse(probe._is_idle_rx(self.dev, reply))
        self.assertEqual(self.fw.request_ids(), [1, 2, 3])
        self.assertTrue(self.dev._xlcan_desync)

    def test_final_drain_acknowledges_last_stage(self):
        self.fw.add(7)
        reply = probe.send_op(self.dev, 0x21, read_timeout_ms=30)
        self.assertEqual(reply[8], 1)
        self.assertEqual(len(self.fw.ring), 1)
        probe.ack_rx(self.dev, reply)
        self.assertTrue(probe._v020_finish_rx(self.dev))
        self.assertEqual(len(self.fw.ring), 0)
        self.assertIsNone(self.fw.staged)
        self.assertEqual(self.fw.ack_ids()[-1], 1)

    def test_final_drain_without_prior_pump_still_checks_fw_stage(self):
        self.assertTrue(probe._v020_finish_rx(self.dev))
        self.assertEqual(self.fw.request_ids(), [1])
        self.assertIsNotNone(self.dev._xlcan_v020_pump)

    def test_invalid_dlc_is_not_ackable(self):
        raw = bytearray(record(1))
        raw[7] = 9
        self.fw.ring.append(bytes(raw))
        reply = probe.send_op(self.dev, 0x21, read_timeout_ms=30)
        self.assertIsNone(reply)
        pump = self.dev._xlcan_v020_pump
        self.assertIsNone(pump.last_complete_id)
        self.assertEqual(pump.outstanding_id, 1)
        self.assertIsNotNone(self.dev._xlcan_last_error)

    def test_kernel_receive_path_uses_op21_parser_on_every_exit(self):
        source = (ROOT / "kernel" / "xlcan" / "xlcan.c").read_text()
        body = source.split("static int xlcan_rx_reply_recv", 1)[1]
        body = body.split("static int xlcan_rx_xfer", 1)[0]
        self.assertEqual(body.count("xlcan_rx_reply_check("), 2)
        self.assertNotIn("xlcan_reply_check(", body)
        self.assertIn("got += actual;", body)

    def test_kernel_trailing_drop_and_timeout_guards_are_present(self):
        source = (ROOT / "kernel" / "xlcan" / "xlcan.c").read_text()
        receive = source.split("static int xlcan_rx_reply_recv", 1)[1]
        receive = receive.split("static int xlcan_rx_xfer", 1)[0]
        self.assertEqual(receive.count("xlcan_rx_trailing_check("), 2)
        self.assertIn("ret != NET_RX_SUCCESS", source)
        self.assertIn("rx_retry_records", source)
        self.assertIn("ret == -ETIMEDOUT ? -EIO : ret", source)

    def test_expected_ident_is_v020(self):
        self.assertEqual(probe.EXPECTED_IDENT, "openfw cancase-openfw v0.20")

    def test_abnahme_b1_gates_are_v020_and_strict_50_of_50(self):
        script = (ROOT / "kernel" / "xlcan" / "test" /
                  "xlcan_abnahme_ch0.sh").read_text()
        self.assertIn("FW-Ident: openfw cancase-openfw v0\\.20", script)
        self.assertNotIn("FW-Ident: openfw cancase-openfw v0\\.18", script)
        self.assertIn('[ "$n" = "50" ] && pass "D3: 50/50 Frames empfangen"', script)
        self.assertNotIn('D3: nur $n/50 (>=45, Toleranz)', script)


if __name__ == "__main__":
    unittest.main(verbosity=2)
