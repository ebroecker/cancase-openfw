#!/usr/bin/env python3
import csv
import hashlib
import struct
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import v020_config1 as a1
import v020_peek_ack as v020


def reply(op, payload=b"", status=0):
    return struct.pack("<HHIII", 0x90, status, op, 0, len(payload)) + payload


def rx_record(seq, tick=1000):
    return struct.pack("<IBBBBI8s", tick + seq, 0, 0, 0, 8, a1.ORACLE_ID,
                       a1.ORACLE_DATA[seq])


def rx_reply(*records):
    return v020.build_reply(1, records)


def diag_reply():
    p = bytearray(42)
    struct.pack_into("<III", p, 4, 1, 50, 0)
    struct.pack_into("<i", p, 19, 0)
    p[24] = 4
    return reply(0x46, bytes(p))


class ParserTests(unittest.TestCase):
    def test_rx_roundtrip_and_strict_lengths(self):
        raw = rx_reply(rx_record(0), rx_record(1))
        records = a1.parse_rx_reply(raw)
        self.assertEqual([r["data"] for r in records],
                         [a1.ORACLE_DATA[0], a1.ORACLE_DATA[1]])
        with self.assertRaises(ValueError):
            a1.parse_rx_reply(raw[:-1])
        with self.assertRaises(ValueError):
            a1.parse_rx_reply(raw + b"\0")
        bad_op = bytearray(raw)
        bad_op[0] = 0xA3
        with self.assertRaises(ValueError):
            a1.parse_rx_reply(bytes(bad_op))
        bad_dlc = bytearray(rx_record(0))
        bad_dlc[7] = 9
        with self.assertRaises(ValueError):
            a1.parse_rx_reply(rx_reply(bytes(bad_dlc)))

    def test_release_pins_are_not_cli_overridable(self):
        with self.assertRaises(SystemExit):
            a1.main(["firmware.bin", "--expected-md5", "0" * 32])
        with self.assertRaises(SystemExit):
            a1.main(["firmware.bin", "--expected-ident", "modified"])

    def test_config_and_tx_reply_gates(self):
        self.assertTrue(a1.config_reply_ok(reply(0x25, b"\0")))
        self.assertFalse(a1.config_reply_ok(reply(0x25, b"\1")))
        self.assertFalse(a1.config_reply_ok(reply(0x25, b"\0", status=3)))
        self.assertTrue(a1.tx_reply_ok(reply(0x23, b"\0")))
        self.assertFalse(a1.tx_reply_ok(reply(0x23, b"\2")))

    def test_ident_requires_exact_header_and_length(self):
        ident = a1.EXPECTED_IDENT.encode()
        self.assertEqual(a1.parse_ident_reply(reply(0x33, ident),
                                              a1.EXPECTED_IDENT),
                         a1.EXPECTED_IDENT)
        self.assertIsNone(a1.parse_ident_reply(reply(0x33, ident, status=3),
                                               a1.EXPECTED_IDENT))
        self.assertIsNone(a1.parse_ident_reply(reply(0x33, ident)[:-1],
                                               a1.EXPECTED_IDENT))
        self.assertIsNone(a1.parse_ident_reply(reply(0x33, b"wrong"),
                                               a1.EXPECTED_IDENT))

    def test_oracle_verdict_fail_closed(self):
        self.assertEqual(a1.parse_oracle_verdict(
            "ORAKEL-URTEIL: GRUEN (Treffer=1, erwartet 1; Hintergrund=0)"),
            {"verdict": "GRUEN", "hits": 1, "background": 0})
        self.assertEqual(a1.parse_oracle_verdict(
            "ORAKEL-URTEIL: ROT (Treffer=1, erwartet 1; Hintergrund=2)"
            )["background"], 2)
        self.assertIsNone(a1.parse_oracle_verdict("Stick-Preflight GRUEN"))

    def test_diag_layout(self):
        diag = a1.parse_diag_reply(diag_reply())
        self.assertEqual(diag["tx_count"], 1)
        self.assertEqual(diag["rx_count"], 50)
        self.assertEqual(diag["last_tx_rc"], 0)
        self.assertEqual(diag["fw_state"], 4)
        self.assertTrue(a1.final_diag_ok(diag))
        self.assertFalse(a1.final_diag_ok(dict(diag, rx_count=49)))
        self.assertFalse(a1.final_diag_ok(dict(diag, fw_state=2)))
        self.assertFalse(a1.final_diag_ok(dict(diag, last_tx_rc=-2)))

    def test_d3_duplicate_and_unexpected_are_not_green(self):
        stats = a1.RxPumpStats()
        records = [a1.parse_rx_reply(rx_reply(rx_record(seq)))[0]
                   for seq in range(50)]
        stats.add_records(records)
        self.assertTrue(stats.d3_ok())
        stats.add_records(records[:1])
        self.assertFalse(stats.d3_ok())


class FakeRunTests(unittest.TestCase):
    def args(self, root, image, md5):
        return SimpleNamespace(
            artifact_dir=str(root / "artifacts"), image=str(image),
            oracle_script=str(root / "oracle.py"), oracle_port="FAKE",
            expected_ident=a1.EXPECTED_IDENT, expected_md5=md5)

    def test_wrong_md5_stops_before_usb(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "fw.bin"
            image.write_bytes(b"not-the-release")
            args = self.args(root, image, a1.NORMAL_BUILD_MD5)
            with mock.patch.object(a1, "open_device") as open_dev:
                rc = a1.run(args)
            self.assertEqual(rc, 2)
            open_dev.assert_not_called()

    def test_complete_fake_run_is_green(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            image = root / "fw.bin"
            image.write_bytes(b"fake-normal-release")
            md5 = hashlib.md5(image.read_bytes()).hexdigest()
            args = self.args(root, image, md5)

            class FakeDev:
                def __init__(self):
                    self.cfg = SimpleNamespace(bConfigurationValue=1)
                    self.set_config_calls = []
                    self._xlcan_v020_pump = mock.Mock()
                    self._xlcan_last_got = 0
                    self._xlcan_last_read_timeout = False
                    self._xlcan_last_write_error = None
                    self._xlcan_last_error = None
                    self._xlcan_desync = False

                def get_active_configuration(self):
                    return self.cfg

                def set_configuration(self, value):
                    self.set_config_calls.append(value)
                    raise AssertionError("set_configuration ist in A1 verboten")

            fake_dev = FakeDev()
            sent = []
            rx_index = [0]
            finish_calls = []

            def fake_send_op(dev, op, payload=b"", **kwargs):
                sent.append((op, payload))
                if op == 0x21:
                    seq = rx_index[0]
                    rx_index[0] += 1
                    raw = rx_reply(rx_record(seq))
                    dev._xlcan_last_got = len(raw)
                    return raw
                if op == 0x25:
                    return reply(0x25, b"\0")
                if op == 0x23:
                    return reply(0x23, b"\0")
                if op == 0x46:
                    return diag_reply()
                raise AssertionError("unexpected op %02x" % op)

            class FakeProc:
                pass

            def fake_start(script, port, artifact_dir, name, extra):
                path = artifact_dir / (name + ".log")
                path.write_text("Stick-Preflight GRUEN\n")
                return FakeProc(), path.open("a"), path

            def fake_pump(dev, stats, proc, handle, log_path, artifact_dir,
                          ready_callback=None, **kwargs):
                if stats.phase == "D3":
                    for _seq in range(50):
                        a1.poll_rx_once(dev, stats)
                else:
                    now = time.monotonic()
                    ready_callback(now)
                    ready_callback(now + 2.0)
                    handle.write("ORAKEL-URTEIL: GRUEN (Treffer=1, erwartet 1; "
                                 "Hintergrund=0)\n")
                    handle.flush()
                handle.close()
                return 0

            def fake_finish(dev, deliver=None):
                finish_calls.append(deliver)
                if not callable(deliver):
                    raise AssertionError("final drain ohne Consumer")
                deliver([])
                return True

            with mock.patch.object(a1, "NORMAL_BUILD_MD5", md5), \
                 mock.patch.object(a1, "open_device", return_value=fake_dev), \
                 mock.patch.object(a1.fwloader, "drain"), \
                 mock.patch.object(a1.fwloader, "query_identity", return_value="boot"), \
                 mock.patch.object(a1.fwloader, "identity_41"), \
                 mock.patch.object(a1.fwloader, "download"), \
                 mock.patch.object(a1.fwloader, "start"), \
                 mock.patch.object(a1, "drain_for"), \
                 mock.patch.object(a1, "ident_with_retries",
                                   return_value=a1.EXPECTED_IDENT), \
                 mock.patch.object(a1.wire, "send_op", side_effect=fake_send_op), \
                 mock.patch.object(a1.wire, "_v020_finish_rx", side_effect=fake_finish), \
                 mock.patch.object(a1, "start_oracle", side_effect=fake_start), \
                 mock.patch.object(a1, "pump_oracle", side_effect=fake_pump), \
                 mock.patch.object(a1.usb.util, "dispose_resources"):
                rc = a1.run(args)

            self.assertEqual(rc, 0)
            self.assertEqual(fake_dev._xlcan_v020_pump.ack.call_count, 50)
            self.assertEqual(len(finish_calls), 1)
            self.assertTrue(callable(finish_calls[0]))
            config = [p for op, p in sent if op == 0x25]
            self.assertEqual(config, [struct.pack("<IIB", 500000, 0, 0)])
            tx_payloads = [p for op, p in sent if op == 0x23]
            self.assertEqual(tx_payloads, [struct.pack(
                "<BBBBI8s", 0, 0, 4, 0, 0x123, b"\xDE\xAD\xBE\xEF" + bytes(4))])
            self.assertEqual(fake_dev.set_config_calls, [])
            with (root / "artifacts/a1_summary.csv").open() as handle:
                rows = list(csv.DictReader(handle))
            self.assertTrue(rows)
            self.assertTrue(all(row["ok"] == "1" for row in rows), rows)
            with (root / "artifacts/a1_d3_frames.csv").open() as handle:
                frames = list(csv.DictReader(handle))
            self.assertEqual(len(frames), 50)
            self.assertTrue(all(row["received_count"] == "1" for row in frames))


if __name__ == "__main__":
    unittest.main()
