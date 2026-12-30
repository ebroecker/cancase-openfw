#!/usr/bin/env python3
"""Offline mock/fault-injection suite for openfw v0.20 OP21 Peek+ACK."""

from collections import deque
import struct
import threading
import time
import unittest

import v020_peek_ack as p


def record(seq):
    return struct.pack("<IBBBBI8s", seq, 0, 0, 0, 4, 0x100 + seq,
                       struct.pack("<I", seq) + b"\0" * 4)


def record_seq(raw):
    return struct.unpack_from("<I", raw, 12)[0]


class FakeFirmware:
    """Stateful FW ring/staging model with deterministic USB fault injection."""

    def __init__(self):
        self.ring = deque()
        self.staged = None  # {"id": request_id, "records": tuple}
        self.writes = []
        self.read_chunks = deque()
        self.write_index = 0
        self.reply_index = 0
        self.drop_out = lambda index: False
        self.drop_reply = lambda index: False
        self.dropped_out = 0
        self.dropped_replies = 0
        self.chunk_size = None
        self.partial_timeout_after = None
        self.partial_timeout_done = False
        self.reads_since_reply = 0
        self.late_reply = None
        self.extra_tail = b""

    def add(self, seq):
        raw = record(seq)
        if len(self.ring) >= p.MAX_RECORDS - 1:
            if self.staged is not None:
                return  # protected un-ACKed stage: drop newest
            self.ring.popleft()
        self.ring.append(raw)

    def write(self, cmd):
        index = self.write_index
        self.write_index += 1
        self.writes.append(bytes(cmd))
        if self.drop_out(index):
            self.dropped_out += 1
            return
        self.reads_since_reply = 0
        self.partial_timeout_done = False
        self.assert_command(cmd)
        request_id, ack_id, max_records = struct.unpack_from("<IIB", cmd, 8)

        if (self.staged is not None and ack_id != 0 and
                ack_id == self.staged["id"]):
            for _ in self.staged["records"]:
                self.ring.popleft()
            self.staged = None

        if self.staged is not None:
            records = self.staged["records"]
            # Re-emission changes only the correlation ID, never the records.
            self.staged["id"] = request_id
        else:
            records = tuple(list(self.ring)[:max_records])
            if records:
                self.staged = {"id": request_id, "records": records}

        reply_index = self.reply_index
        self.reply_index += 1
        if self.drop_reply(reply_index):
            self.dropped_replies += 1
            return
        raw = p.build_reply(request_id, records) + self.extra_tail
        if self.late_reply is not None:
            self.read_chunks.append(self.late_reply)
            self.late_reply = None
        if self.chunk_size:
            for offset in range(0, len(raw), self.chunk_size):
                self.read_chunks.append(raw[offset:offset + self.chunk_size])
        else:
            self.read_chunks.append(raw)

    @staticmethod
    def assert_command(cmd):
        if len(cmd) != p.CMD_LEN:
            raise AssertionError("bad command length %d" % len(cmd))
        op, zero, plen = struct.unpack_from("<HHI", cmd, 0)
        if (op, zero, plen) != (p.OP_RX_POLL, 0, p.CMD_PAYLOAD_LEN):
            raise AssertionError("bad command header")

    def read(self, _timeout_ms):
        if (self.partial_timeout_after is not None and
                not self.partial_timeout_done and
                self.reads_since_reply >= self.partial_timeout_after):
            self.partial_timeout_done = True
            raise TimeoutError()
        if not self.read_chunks:
            raise TimeoutError()
        self.reads_since_reply += 1
        return self.read_chunks.popleft()

    def request_ids(self):
        return [struct.unpack_from("<I", cmd, 8)[0] for cmd in self.writes]

    def ack_ids(self):
        return [struct.unpack_from("<I", cmd, 12)[0] for cmd in self.writes]


class CodecTests(unittest.TestCase):
    def test_request_vector(self):
        raw = p.build_request(0x11223344, 0x55667788, 16)
        self.assertEqual(len(raw), 17)
        self.assertEqual(raw.hex(), "2100000009000000443322118877665510")

    def test_reply_vector_and_record_boundaries(self):
        rec = record(7)
        raw = p.build_reply(0x11223344, [rec])
        self.assertEqual(len(raw), 29)
        self.assertEqual(raw[:9].hex(), "a100000044332211" + "01")
        parsed = p.parse_reply(raw, 0x11223344)
        self.assertEqual(parsed.records, (rec,))
        self.assertEqual(record_seq(parsed.records[0]), 7)

    def test_bad_lengths_ids_and_coalescing_are_rot(self):
        rec = record(1)
        raw = p.build_reply(2, [rec])
        cases = [
            (raw[:8], 2),
            (raw[:-1], 2),
            (raw + b"\0", 2),
            (raw, 3),
            (p.build_reply(2, [rec], errcode=2), 2),
        ]
        for buf, request_id in cases:
            with self.subTest(got=len(buf), request_id=request_id):
                with self.assertRaises((p.PeekAckReplyError, ValueError)):
                    p.parse_reply(buf, request_id)
        with self.assertRaises(ValueError):
            p.build_reply(2, [rec] * 17)

    def test_request_validation(self):
        for args in [(0, 0, 16), (1, 0, 17), (-1, 0, 16),
                     (1, 0x100000000, 16)]:
            with self.subTest(args=args), self.assertRaises(ValueError):
                p.build_request(*args)


class PumpTests(unittest.TestCase):
    def make_pump(self, fw=None, delivered=None):
        fw = fw or FakeFirmware()
        delivered = delivered if delivered is not None else []
        pump = p.PeekAckPump(fw.write, fw.read, sleep=lambda _seconds: None)
        return fw, pump, delivered

    def test_fragmentation_at_every_boundary(self):
        rec = record(9)
        raw = p.build_reply(1, [rec])
        for split in range(len(raw) + 1):
            with self.subTest(split=split):
                chunks = deque(x for x in (raw[:split], raw[split:]) if x)
                writes = []
                pump = p.PeekAckPump(
                    writes.append,
                    lambda _ms: chunks.popleft() if chunks else (_ for _ in ()).throw(TimeoutError()),
                    sleep=lambda _seconds: None)
                reply = pump.poll(attempts=1, deliver=lambda _records: None)
                self.assertEqual(reply.records, (rec,))
                self.assertEqual(pump.last_complete_id, 1)
                self.assertEqual(len(writes), 1)

    def test_nonempty_reply_requires_explicit_consumer_ack(self):
        fw, pump, _delivered = self.make_pump()
        fw.add(1)
        reply = pump.poll(attempts=1)
        self.assertEqual(reply.n, 1)
        self.assertIsNone(pump.last_complete_id)
        self.assertEqual(pump.outstanding_id, 1)
        self.assertEqual(len(fw.ring), 1)
        with self.assertRaises(p.PeekAckError):
            pump.poll(attempts=1)
        pump.ack(reply)
        self.assertEqual(pump.last_complete_id, 1)
        self.assertIsNone(pump.outstanding_id)
        empty = pump.poll(attempts=1)
        self.assertEqual(empty.n, 0)
        self.assertEqual(len(fw.ring), 0)

    def test_split_trailing_bytes_are_rejected_before_delivery(self):
        fw, pump, delivered = self.make_pump()
        fw.add(2)
        original_write = fw.write

        def write_with_split_tail(cmd):
            original_write(cmd)
            fw.read_chunks.append(b"trailing")

        fw.write = write_with_split_tail
        pump._write = write_with_split_tail
        with self.assertRaises(p.PeekAckReplyError):
            pump.poll(attempts=1, deliver=delivered.extend)
        self.assertEqual(delivered, [])
        self.assertIsNone(pump.last_complete_id)
        self.assertIsNone(pump.outstanding_id)

    def test_final_drain_refuses_silent_discard(self):
        fw, pump, delivered = self.make_pump()
        fw.add(3)
        with self.assertRaises(p.PeekAckError):
            pump.drain_until_empty()
        self.assertEqual(delivered, [])
        self.assertIsNone(pump.last_complete_id)
        self.assertEqual(len(fw.ring), 1)
        pump.abort()
        pump.drain_until_empty(deliver=delivered.extend)
        self.assertEqual([record_seq(r) for r in delivered], [3])
        self.assertEqual(len(fw.ring), 0)

    def test_concurrent_poll_calls_are_serialized(self):
        fw = FakeFirmware()
        active = 0
        max_active = 0
        errors = []

        def write(cmd):
            nonlocal active, max_active
            active += 1
            max_active = max(max_active, active)
            time.sleep(0.001)
            fw.write(cmd)
            active -= 1

        pump = p.PeekAckPump(write, fw.read, sleep=lambda _seconds: None)

        def worker():
            try:
                pump.poll(attempts=1)
            except Exception as exc:  # pragma: no cover - failure diagnostic
                errors.append(exc)

        threads = [threading.Thread(target=worker) for _ in range(2)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()
        self.assertEqual(errors, [])
        self.assertEqual(max_active, 1)
        self.assertEqual(len(fw.writes), 2)

    def test_reply_loss_reemits_then_ack_commits_once(self):
        fw, pump, delivered = self.make_pump()
        fw.add(1)
        fw.drop_reply = lambda index: index == 0
        first = pump.poll(attempts=2, deliver=delivered.extend)
        self.assertEqual(first.request_id, 2)
        self.assertEqual([record_seq(r) for r in first.records], [1])
        self.assertEqual(delivered, list(first.records))
        self.assertEqual(fw.request_ids(), [1, 2])
        self.assertEqual(fw.ack_ids(), [0, 0])
        self.assertEqual(len(fw.ring), 1)  # un-ACKed stage remains logical RXQ data

        second = pump.poll(deliver=delivered.extend)
        self.assertEqual(second.n, 0)
        self.assertEqual(fw.ack_ids(), [0, 0, 2])
        self.assertEqual(len(fw.ring), 0)
        self.assertIsNone(fw.staged)
        self.assertEqual(len(delivered), 1)

    def test_reemit_may_exceed_new_lower_max_records(self):
        fw, pump, delivered = self.make_pump()
        for seq in range(15):
            fw.add(seq)
        fw.drop_reply = lambda index: index == 0
        with self.assertRaises(p.PeekAckTimeout):
            pump.poll(attempts=1, max_records=16)
        reply = pump.poll(attempts=1, max_records=1,
                          deliver=delivered.extend)
        self.assertEqual(reply.n, 15)
        self.assertEqual(len(delivered), 15)
        empty = pump.poll(attempts=1, max_records=1,
                          deliver=delivered.extend)
        self.assertEqual(empty.n, 0)
        self.assertEqual(len(fw.ring), 0)

    def test_out_loss_retry_does_not_change_ring_or_stage(self):
        fw, pump, delivered = self.make_pump()
        fw.add(2)
        fw.drop_out = lambda index: index == 0
        reply = pump.poll(attempts=2, deliver=delivered.extend)
        self.assertEqual(reply.request_id, 2)
        self.assertEqual(fw.dropped_out, 1)
        self.assertEqual(len(fw.ring), 1)
        self.assertEqual(fw.staged["id"], 2)
        self.assertEqual([record_seq(r) for r in delivered], [2])
        pump.poll(deliver=delivered.extend)
        self.assertEqual(len(fw.ring), 0)
        self.assertEqual(len(delivered), 1)

    def test_double_peek_and_wrong_ack_never_commit(self):
        fw, _pump, _delivered = self.make_pump()
        fw.add(3)
        fw.add(4)
        fw.write(p.build_request(1, 0, 16))
        first = p.parse_reply(fw.read_chunks.popleft(), 1)
        fw.write(p.build_request(2, 0, 16))
        second = p.parse_reply(fw.read_chunks.popleft(), 2)
        self.assertEqual(first.records, second.records)
        self.assertEqual(len(fw.ring), 2)

        # Direct wrong ACK: re-emission gets a new staging ID but no commit.
        fw.write(p.build_request(50, 999, 16))
        wrong = p.parse_reply(fw.read_chunks.popleft(), 50)
        self.assertEqual(wrong.records, first.records)
        self.assertEqual(len(fw.ring), 2)
        fw.write(p.build_request(51, 50, 16))
        committed = p.parse_reply(fw.read_chunks.popleft(), 51)
        self.assertEqual(committed.n, 0)
        self.assertEqual(len(fw.ring), 0)

    def test_partial_timeout_is_rot_then_safe_reemission(self):
        fw, pump, delivered = self.make_pump()
        fw.add(5)
        fw.chunk_size = 5
        fw.partial_timeout_after = 1
        with self.assertRaises(p.PeekAckReplyError):
            pump.poll(attempts=1, deliver=delivered.extend)
        self.assertEqual(delivered, [])
        self.assertIsNone(pump.last_complete_id)
        self.assertEqual(len(fw.ring), 1)

        fw.partial_timeout_after = None
        fw.chunk_size = None
        fw.read_chunks.clear()  # host quarantine/drain after the ROT barrier
        reply = pump.poll(attempts=1, deliver=delivered.extend)
        self.assertEqual(reply.request_id, 2)
        self.assertEqual([record_seq(r) for r in delivered], [5])
        pump.poll(deliver=delivered.extend)
        self.assertEqual(len(fw.ring), 0)
        self.assertEqual(len(delivered), 1)

    def test_late_and_coalesced_replies_are_fail_closed(self):
        for kind in ("late", "coalesced"):
            with self.subTest(kind=kind):
                fw, pump, delivered = self.make_pump()
                fw.add(6)
                if kind == "late":
                    fw.late_reply = p.build_reply(999, [])
                else:
                    fw.extra_tail = p.build_reply(999, [])
                with self.assertRaises(p.PeekAckReplyError):
                    pump.poll(attempts=1, deliver=delivered.extend)
                self.assertEqual(delivered, [])
                self.assertIsNone(pump.last_complete_id)
                self.assertIsNone(pump.outstanding_id)
                self.assertEqual(len(fw.ring), 1)

    def test_short_out_write_is_error_not_zero_byte_retry(self):
        pump = p.PeekAckPump(lambda _cmd: 3,
                             lambda _ms: (_ for _ in ()).throw(TimeoutError()),
                             sleep=lambda _seconds: None)
        with self.assertRaises(p.PeekAckError):
            pump.poll(attempts=3)
        self.assertIsNone(pump.outstanding_id)
        self.assertIsNone(pump.last_complete_id)
        self.assertEqual(pump.next_request_id, 1)

    def test_empty_reply_is_success_not_retry(self):
        fw, pump, _delivered = self.make_pump()
        reply = pump.poll(attempts=1)
        self.assertEqual(reply.n, 0)
        self.assertEqual(pump.retry_count, 0)
        self.assertEqual(pump.last_complete_id, 1)
        self.assertEqual(len(fw.writes), 1)

    def test_delivery_failure_does_not_make_reply_ackable(self):
        fw, pump, delivered = self.make_pump()
        fw.add(7)

        failed = [False]

        def fail_once(records):
            if not failed[0]:
                failed[0] = True
                raise RuntimeError("injected delivery failure")
            delivered.extend(records)

        with self.assertRaises(RuntimeError):
            pump.poll(attempts=1, deliver=fail_once)
        self.assertIsNone(pump.last_complete_id)
        pump.abort()  # after quarantine, without ACK
        reply = pump.poll(attempts=1, deliver=fail_once)
        self.assertEqual(reply.request_id, 2)
        self.assertEqual(fw.ack_ids(), [0, 0])
        self.assertEqual([record_seq(r) for r in delivered], [7])

    def test_request_id_wrap_skips_zero(self):
        fw, pump, _delivered = self.make_pump()
        pump.next_request_id = 0xFFFFFFFE
        self.assertEqual(pump.poll(attempts=1).request_id, 0xFFFFFFFF)
        self.assertEqual(pump.poll(attempts=1).request_id, 1)
        self.assertNotIn(0, fw.request_ids())

    def test_final_drain_confirms_empty_staging(self):
        fw, pump, delivered = self.make_pump()
        for seq in range(3):
            fw.add(seq)
            pump.poll(deliver=delivered.extend)
        empty = pump.drain_until_empty(deliver=delivered.extend)
        self.assertEqual(empty.n, 0)
        self.assertEqual(len(fw.ring), 0)
        self.assertIsNone(fw.staged)
        self.assertIsNone(pump.outstanding_id)

    def test_final_drain_rejects_zero_max_records(self):
        fw, pump, _delivered = self.make_pump()
        fw.add(1)
        with self.assertRaises(ValueError):
            pump.drain_until_empty(max_records=0)
        self.assertEqual(len(fw.writes), 0)
        self.assertEqual(len(fw.ring), 1)

    def test_12000_frames_with_one_percent_out_loss_zero_loss(self):
        fw, pump, delivered = self.make_pump()
        fw.drop_out = lambda index: index % 100 == 0
        for seq in range(12000):
            fw.add(seq)
            pump.poll(attempts=4, deliver=delivered.extend)
        pump.drain_until_empty(attempts=4, deliver=delivered.extend)

        sequences = [record_seq(raw) for raw in delivered]
        self.assertEqual(sequences, list(range(12000)))
        self.assertEqual(len(set(sequences)), 12000)
        self.assertGreater(fw.dropped_out, 100)
        self.assertEqual(len(fw.ring), 0)
        self.assertIsNone(fw.staged)
        self.assertEqual(pump.ack_request_id, fw.request_ids()[-1])


if __name__ == "__main__":
    unittest.main(verbosity=2)
