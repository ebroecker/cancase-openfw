#!/usr/bin/env python3
"""Offline contract tests for the CANcase python-can backend."""

from collections import deque
import hashlib
from types import SimpleNamespace
import struct
import tempfile
import threading
import time
import unittest
from pathlib import Path

import can
import usb.core
from can.exceptions import (
    CanInitializationError,
    CanInterfaceNotImplementedError,
    CanOperationError,
    CanTimeoutError,
)

import cancase_interface as ci
import v020_peek_ack as pump_codec
from .test_v020_peek_ack import FakeFirmware, record


def generic_reply(op, payload=b"", status=0):
    return (struct.pack("<HHHHII", 0x90, status, op, 0, 0, len(payload)) +
            payload)


class FakeLoader:
    def __init__(self, mode="boot"):
        self.mode = mode
        self.calls = []
        self.image = None

    def query_identity(self, _dev):
        self.calls.append("query")
        return self.mode

    def identity_41(self, _dev):
        self.calls.append("identity_41")

    def download(self, _dev, image):
        self.calls.append("download")
        self.image = bytes(image)

    def start(self, _dev):
        self.calls.append("start")


class FakeAdapter:
    """PyUSB-shaped fake; OP21 accepts ready=1, never a length of 1."""

    def __init__(self, *, ident=ci.EXPECTED_IDENT, config=1,
                 kernel_active=False):
        self.ident = ident
        self.config = config
        self.kernel_active = kernel_active
        self.fw = FakeFirmware()
        self.bc_recv_ready = 1
        self.generic = deque()
        self.generic_drop = set()
        self.writes = []
        self.op21_writes = []
        self.tx_payloads = []
        self.generic_ops = []
        self.diag_channels = []
        self.short_write_ops = set()
        self.write_timeouts = []
        self.rx_total = 0
        self.tx_total = 0
        self.last_tx_rc = 0
        self.opened = False
        self.closed = False
        self.claim_calls = 0
        self.ctrl_calls = []
        self._op21_mode = False
        self.read_delay_s = 0

    def open(self):
        if self.kernel_active:
            raise CanInitializationError("active kernel driver")
        if self.config != 1:
            raise CanInitializationError("config != 1")
        self.opened = True
        self.closed = False
        self.claim_calls += 1

    def close(self):
        self.opened = False
        self.closed = True

    def get_active_configuration(self):
        return SimpleNamespace(bConfigurationValue=self.config)

    def is_kernel_driver_active(self, _interface):
        return self.kernel_active

    def add(self, seq):
        self.fw.add(seq)
        self.rx_total += 1

    def add_raw(self, raw):
        self.fw.ring.append(bytes(raw))
        self.rx_total += 1

    def write(self, ep, data, timeout):
        self.write_timeouts.append(timeout)
        assert self.opened
        assert ep == ci.EP_OUT
        data = bytes(data)
        self.writes.append(data)
        op = struct.unpack_from("<H", data, 0)[0]
        if op == 0x21:
            # The boot code reports ready=1 separately from the 17 B command.
            assert self.bc_recv_ready == 1
            assert len(data) == 17
            assert struct.unpack_from("<I", data, 4)[0] == 9
            self._op21_mode = True
            self.op21_writes.append(data)
            self.fw.write(data)
            return len(data)

        self._op21_mode = False
        self.generic_ops.append(op)
        payload = data[8:]
        if op in self.short_write_ops:
            raise CanOperationError("injected short USB OUT write")
        if op in self.generic_drop:
            return len(data)
        if op == 0x33:
            self.generic.append(generic_reply(op, self.ident.encode("ascii")))
        elif op == 0x25:
            assert len(payload) == 9
            self.generic.append(generic_reply(op, b"\0"))
        elif op == 0x23:
            assert len(payload) == 16
            self.tx_payloads.append(payload)
            self.tx_total += 1
            self.generic.append(generic_reply(op, b"\0"))
        elif op == 0x46:
            self.diag_channels.append(payload[0])
            self.generic.append(generic_reply(op, self._diag_payload()))
        else:
            raise AssertionError("unexpected op 0x%02x" % op)
        return len(data)

    def _diag_payload(self):
        payload = bytearray(42)
        struct.pack_into("<III", payload, 4, self.tx_total, self.rx_total, 0)
        struct.pack_into("<i", payload, 19,
                         self.last_tx_rc if self.tx_total else -1000)
        payload[24] = 4
        used = len(self.fw.ring)
        payload[16] = used
        payload[17] = 0
        payload[18] = used
        return bytes(payload)

    def read(self, ep, size, timeout):
        del size
        assert self.opened
        assert ep == ci.EP_IN
        if self.read_delay_s:
            time.sleep(self.read_delay_s)
        if self._op21_mode:
            try:
                return self.fw.read(timeout)
            except TimeoutError as exc:
                raise usb.core.USBError("timed out", 110) from exc
        if self.generic:
            return self.generic.popleft()
        raise usb.core.USBError("timed out", 110)

    def ctrl_transfer(self, *args, **kwargs):
        self.ctrl_calls.append((args, kwargs))
        return 0


class CANCaseBusTests(unittest.TestCase):
    def make_bus(self, *, adapter=None, loader=None, **kwargs):
        adapter = adapter or FakeAdapter()
        loader = loader or FakeLoader()
        kwargs.setdefault("poll_interval_s", 0.0005)
        kwargs.setdefault("image", ci.DEFAULT_IMAGE)
        kwargs.setdefault("channel", 0)
        bus = ci.CANCaseBus(
            bitrate=500000,
            adapter=adapter,
            loader=loader,
            **kwargs,
        )
        self.addCleanup(self._cleanup_bus, bus)
        return bus, adapter, loader

    @staticmethod
    def _cleanup_bus(bus):
        if bus._opened:
            try:
                bus.shutdown()
            except CanOperationError:
                pass

    def test_boot_load_runtime_and_pins(self):
        bus, adapter, loader = self.make_bus()
        self.assertEqual(loader.calls,
                         ["query", "identity_41", "download", "start"])
        self.assertEqual(hashlib.md5(loader.image).hexdigest(), ci.EXPECTED_MD5)
        self.assertTrue(bus._transport.loaded_image)
        self.assertEqual(bus.last_ident, ci.EXPECTED_IDENT)
        self.assertEqual(adapter.config, 1)
        self.assertIn(0x25, adapter.generic_ops)
        source = Path(ci.__file__).read_text()
        self.assertNotIn(".set_configuration(", source)
        self.assertNotIn(".detach_kernel_driver(", source)

    def test_existing_runtime_is_not_reloaded(self):
        loader = FakeLoader("firmware")
        bus, _adapter, loader = self.make_bus(loader=loader)
        self.assertEqual(loader.calls, ["query"])
        self.assertFalse(bus._transport.loaded_image)

    def test_active_kernel_driver_fails_closed(self):
        adapter = FakeAdapter(kernel_active=True)
        with self.assertRaises(CanInitializationError):
            self.make_bus(adapter=adapter)
        self.assertEqual(adapter.claim_calls, 0)

    def test_config2_fails_without_reconfiguration(self):
        adapter = FakeAdapter(config=2)
        with self.assertRaises(CanInitializationError):
            self.make_bus(adapter=adapter)
        self.assertEqual(adapter.config, 2)
        self.assertEqual(adapter.claim_calls, 0)

    def test_wrong_md5_fails_before_usb_open(self):
        adapter = FakeAdapter()
        with tempfile.NamedTemporaryFile() as image:
            image.write(b"not the pinned firmware")
            image.flush()
            with self.assertRaises(CanInitializationError):
                self.make_bus(adapter=adapter, image=image.name)
        self.assertFalse(adapter.opened)
        self.assertEqual(adapter.claim_calls, 0)

    def test_ident_mismatch_and_auto_load_false_fail(self):
        with self.assertRaises(CanInitializationError):
            self.make_bus(adapter=FakeAdapter(ident="openfw cancase-openfw v0.19"))
        with self.assertRaises(CanInitializationError):
            self.make_bus(auto_load=False)

    def test_d3_50_roundtrips(self):
        bus, adapter, _loader = self.make_bus()
        for seq in range(50):
            adapter.add(seq)
            msg = bus.recv(timeout=0.1)
            self.assertIsNotNone(msg, seq)
            self.assertEqual(msg.arbitration_id, 0x100 + seq)
            self.assertEqual(msg.data[0], seq & 0xFF)
            self.assertTrue(msg.is_rx)
            self.assertFalse(msg.is_extended_id)
        self.assertEqual(bus.stats["rx_frames"], 50)
        self.assertEqual(bus.stats["transport_errors"], 0)

    def test_batch_is_fully_delivered_before_next_ack(self):
        bus, adapter, _loader = self.make_bus()
        for seq in (1, 2, 3):
            adapter.add(seq)
        ids = [bus.recv(timeout=0.1).arbitration_id for _ in range(3)]
        self.assertEqual(ids, [0x101, 0x102, 0x103])
        self.assertEqual(len(adapter.fw.ring), 3)  # ACK is carried by next OUT
        self.assertIsNone(bus.recv(timeout=0.02))
        self.assertEqual(len(adapter.fw.ring), 0)
        self.assertIsNone(adapter.fw.staged)

    def test_shared_ring_demultiplexes_other_channel_without_loss(self):
        bus, adapter, _loader = self.make_bus(channel=0)
        other = bytearray(record(2))
        other[4] = 1
        adapter.add(1)
        adapter.add_raw(other)
        msg = bus.recv(timeout=0.1)
        self.assertEqual((msg.arbitration_id, msg.channel), (0x101, 0))
        self.assertEqual([(m.arbitration_id, m.channel)
                          for m in bus.other_channel_messages], [(0x102, 1)])
        self.assertEqual(bus.stats["rx_frames"], 1)
        self.assertEqual(bus.stats["other_channel_records"], 1)
        self.assertEqual(bus.stats["transport_errors"], 0)

    def test_channel1_diag_uses_channel1(self):
        bus, adapter, _loader = self.make_bus(channel=1)
        bus.read_diag()
        self.assertEqual(adapter.diag_channels[-1], 1)

    def test_out_loss_retries_with_fresh_request_id(self):
        bus, adapter, _loader = self.make_bus()
        adapter.fw.drop_out = lambda index: index == 0
        adapter.add(7)
        msg = bus.recv(timeout=0.2)
        self.assertEqual(msg.arbitration_id, 0x107)
        self.assertEqual(adapter.fw.dropped_out, 1)
        ids = [struct.unpack_from("<I", cmd, 8)[0]
               for cmd in adapter.op21_writes]
        self.assertEqual(ids[:2], [1, 2])
        self.assertEqual(bus.stats["rx_frames"], 1)

    def test_reply_loss_reemits_without_duplicates(self):
        bus, adapter, _loader = self.make_bus()
        adapter.fw.drop_reply = lambda index: index == 0
        adapter.add(8)
        first = bus.recv(timeout=0.2)
        self.assertEqual(first.arbitration_id, 0x108)
        self.assertIsNone(bus.recv(timeout=0.02))
        self.assertEqual(bus.stats["rx_frames"], 1)
        self.assertEqual(len(adapter.fw.ring), 0)

    def test_valid_empty_reply_counts_idle_not_timeout(self):
        bus, _adapter, _loader = self.make_bus()
        self.assertIsNone(bus.recv(timeout=0.01))
        self.assertGreater(bus.stats["idle_polls"], 0)
        self.assertEqual(bus.stats["timeout_events"], 0)

    def test_got_zero_blocks_generic_out_until_op21_resync(self):
        bus, adapter, _loader = self.make_bus()
        adapter.fw.drop_reply = lambda _index: True
        self.assertIsNone(bus.recv(timeout=0.03))
        self.assertGreater(bus.stats["timeout_events"], 0)
        before = list(adapter.generic_ops)
        with self.assertRaises(CanOperationError):
            bus.send(can.Message(arbitration_id=0x123, data=b"\x01", dlc=1,
                                 is_extended_id=False))
        self.assertEqual(adapter.generic_ops, before)
        self.assertNotIn(0x23, adapter.generic_ops)
        self.assertEqual(bus.stats["transport_errors"], 1)

    def test_valid_op21_resync_reenables_generic_out(self):
        bus, adapter, _loader = self.make_bus()
        adapter.fw.drop_reply = lambda index: index < 3
        self.assertIsNone(bus.recv(timeout=0.03))
        adapter.fw.drop_reply = lambda _index: False
        adapter.add(6)
        self.assertEqual(bus.recv(timeout=0.1).arbitration_id, 0x106)
        bus.send(can.Message(arbitration_id=0x123, data=b"\x01", dlc=1,
                             is_extended_id=False))
        self.assertIn(0x23, adapter.generic_ops)
        self.assertEqual(bus.stats["transport_errors"], 0)

    def test_late_old_request_id_fails_closed_after_quarantine(self):
        bus, adapter, _loader = self.make_bus()
        adapter.fw.drop_reply = lambda index: index < 3
        self.assertIsNone(bus.recv(timeout=0.03))
        adapter.fw.drop_reply = lambda _index: False
        # Arrives only after quarantine, immediately before the current reply.
        adapter.fw.late_reply = pump_codec.build_reply(999, [record(6)])
        with self.assertRaises(CanOperationError):
            bus.recv(timeout=0.1)
        self.assertEqual(bus.stats["rx_frames"], 0)
        self.assertEqual(bus.stats["transport_errors"], 1)
        self.assertTrue(bus._failed)

    def test_short_usb_write_is_transport_error_and_fail_closed(self):
        bus, adapter, _loader = self.make_bus()
        adapter.short_write_ops.add(0x23)
        with self.assertRaises(CanOperationError):
            bus.send(can.Message(arbitration_id=1, data=b"\x01", dlc=1,
                                 is_extended_id=False))
        self.assertEqual(bus.stats["transport_errors"], 1)
        self.assertTrue(bus._failed)
        with self.assertRaises(CanOperationError):
            bus.recv(timeout=0.01)

    def test_recv_zero_does_not_poll_usb(self):
        bus, adapter, _loader = self.make_bus()
        before = len(adapter.writes)
        self.assertIsNone(bus.recv(timeout=0))
        self.assertEqual(len(adapter.writes), before)

    def test_python_can_software_filters(self):
        bus, adapter, _loader = self.make_bus()
        adapter.add(1)
        adapter.add(2)
        bus.set_filters([{"can_id": 0x102, "can_mask": 0x7FF,
                          "extended": False}])
        msg = bus.recv(timeout=0.1)
        self.assertEqual(msg.arbitration_id, 0x102)

    def test_d4_tx_payload(self):
        bus, adapter, _loader = self.make_bus()
        bus.send(can.Message(arbitration_id=0x123,
                             data=b"\xDE\xAD\xBE\xEF", dlc=4,
                             is_extended_id=False))
        expected = struct.pack("<BBBBI8s", 0, 0, 4, 0, 0x123,
                               b"\xDE\xAD\xBE\xEF\0\0\0\0")
        self.assertEqual(adapter.tx_payloads[-1], expected)
        self.assertEqual(bus.stats["tx_frames"], 1)

    def test_tx_validation_and_timeout(self):
        bus, adapter, _loader = self.make_bus()
        with self.assertRaises(CanInterfaceNotImplementedError):
            bus.send(can.Message(arbitration_id=1, is_fd=True, data=b"\0"))
        with self.assertRaises(ValueError):
            bus.send(can.Message(arbitration_id=0x800, data=b"", dlc=0,
                                 is_extended_id=False, check=False))
        with self.assertRaises(ValueError):
            bus.send(can.Message(arbitration_id=1, data=b"\0\0", dlc=1,
                                 is_extended_id=False, check=False))
        with self.assertRaises(CanInterfaceNotImplementedError):
            self.make_bus(receive_own_messages=True)
        adapter.generic_drop.add(0x23)
        with self.assertRaises(CanTimeoutError):
            bus.send(can.Message(arbitration_id=1, data=b"\0", dlc=1,
                                 is_extended_id=False), timeout=0.01)

    def test_shutdown_drains_late_records_and_finishes_with_ident(self):
        bus, adapter, _loader = self.make_bus()
        adapter.add(4)
        adapter.add(5)
        bus.shutdown()
        self.assertEqual([m.arbitration_id for m in bus.late_messages],
                         [0x104, 0x105])
        self.assertEqual(len(adapter.fw.ring), 0)
        self.assertIsNone(adapter.fw.staged)
        self.assertIsNotNone(bus.last_diag)
        self.assertEqual(bus.last_ident, ci.EXPECTED_IDENT)
        self.assertEqual(adapter.generic_ops[-1], 0x33)
        self.assertTrue(adapter.closed)
        bus.shutdown()  # idempotent
        with self.assertRaises(CanOperationError):
            bus.open()

    def test_shutdown_preserves_unread_queue_and_rejects_new_recv(self):
        bus, adapter, _loader = self.make_bus()
        for seq in (1, 2, 3):
            adapter.add(seq)
        self.assertEqual(bus.recv(timeout=0.1).arbitration_id, 0x101)
        bus.shutdown()
        self.assertEqual([m.arbitration_id for m in bus.late_messages],
                         [0x102, 0x103])
        self.assertEqual(bus.stats["queued_messages"], 0)
        with self.assertRaises(CanOperationError):
            bus.recv(timeout=0)

    def test_protocol_error_close_is_bounded_and_quarantined(self):
        bus, adapter, _loader = self.make_bus()
        raw = bytearray(record(1))
        raw[7] = 9
        adapter.add_raw(raw)
        with self.assertRaises(CanOperationError):
            bus.recv(timeout=0.1)
        started = time.monotonic()
        bus.shutdown()
        self.assertLess(time.monotonic() - started, 0.5)
        self.assertTrue(adapter.closed)
        self.assertIsNone(bus.last_diag)

    def test_tx_lock_and_write_use_caller_deadline(self):
        bus, adapter, _loader = self.make_bus()
        locked = threading.Event()
        release = threading.Event()

        def hold_lock():
            with bus._io_lock:
                locked.set()
                release.wait(1.0)

        holder = threading.Thread(target=hold_lock)
        holder.start()
        self.assertTrue(locked.wait(1.0))
        started = time.monotonic()
        with self.assertRaises(CanTimeoutError):
            bus.send(can.Message(arbitration_id=1, data=b"\x01", dlc=1,
                                 is_extended_id=False), timeout=0.01)
        self.assertLess(time.monotonic() - started, 0.2)
        release.set()
        holder.join(1.0)
        self.assertFalse(holder.is_alive())
        self.assertFalse(bus._failed)

        bus.send(can.Message(arbitration_id=1, data=b"\x01", dlc=1,
                             is_extended_id=False), timeout=0.02)
        self.assertLessEqual(adapter.write_timeouts[-1], 20)
        self.assertLess(adapter.write_timeouts[-1], 200)

    def test_rx_lock_acquisition_obeys_absolute_deadline(self):
        bus, adapter, _loader = self.make_bus()
        locked = threading.Event()
        release = threading.Event()

        def hold_lock():
            with bus._transport._io_lock:
                locked.set()
                release.wait(1.0)

        holder = threading.Thread(target=hold_lock)
        holder.start()
        self.assertTrue(locked.wait(1.0))
        before = len(adapter.writes)
        started = time.monotonic()
        self.assertIsNone(bus.recv(timeout=0.01))
        self.assertLess(time.monotonic() - started, 0.2)
        self.assertEqual(len(adapter.writes), before)
        release.set()
        holder.join(1.0)
        self.assertFalse(holder.is_alive())
        self.assertFalse(bus._failed)

    def test_real_python_can_interface_registration(self):
        adapter = FakeAdapter()
        loader = FakeLoader()
        bus = can.Bus(interface="cancase", channel=0, bitrate=500000,
                      ignore_config=True, image=ci.DEFAULT_IMAGE,
                      adapter=adapter, loader=loader, poll_interval_s=0.0005)
        self.addCleanup(self._cleanup_bus, bus)
        self.assertIsInstance(bus, ci.CANCaseBus)
        adapter.add(9)
        self.assertEqual(bus.recv(timeout=0.1).arbitration_id, 0x109)
        bus.shutdown()

    def test_periodic_shutdown_does_not_deadlock(self):
        bus, adapter, _loader = self.make_bus()
        adapter.read_delay_s = 0.001
        bus.send_periodic(can.Message(arbitration_id=0x123,
                                      data=b"\x01", dlc=1,
                                      is_extended_id=False), 0.005)
        time.sleep(0.02)
        thread = threading.Thread(target=bus.shutdown)
        thread.start()
        thread.join(1.0)
        self.assertFalse(thread.is_alive(), "shutdown deadlocked")
        self.assertTrue(adapter.closed)


if __name__ == "__main__":
    unittest.main(verbosity=2)
