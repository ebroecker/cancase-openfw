#!/usr/bin/env python3
"""python-can backend for CANcase XL running openfw v0.21.

The transport uses the proven config-1 RAM loader and the v0.20 OP21
Peek+ACK pump.  It never calls set_configuration() and never detaches a
kernel driver.  PyUSB/libusb supplies usbdevfs on Linux and WinUSB on
Windows (Zadig).  CAN FD and receive_own_messages=True are unsupported.

The controller remains on-bus after shutdown(); only a power cycle returns
the box to its boot code.  OP23 send() confirms parse acceptance, not a CAN
bus acknowledgement.  Final OP21 drain, OP46 diagnostics and OP33 ident are
performed during normal shutdown.
"""

from collections import deque
from contextlib import contextmanager
import hashlib
import os
from pathlib import Path
import struct
import threading
import time

import usb.core
import usb.util

import can
from can.exceptions import (
    CanInitializationError,
    CanInterfaceNotImplementedError,
    CanOperationError,
    CanTimeoutError,
)

import fwloader
from v020_peek_ack import (
    PeekAckPump,
    PeekAckReplyError,
    PeekAckTimeout,
)

VID = fwloader.VID
PID = fwloader.PID
EP_OUT = fwloader.EP_OUT
EP_IN = fwloader.EP_IN
EXPECTED_IDENT = "openfw cancase-openfw v0.21"
EXPECTED_MD5 = "a85793d985639ef1bd4e0265b54ea366"
DEFAULT_IMAGE = (Path(__file__).resolve().parents[2] /
                 "kernel/xlcan/fw/cancase-openfw.bin")
REPLY_CAP = 512
RECORD_LEN = 20


class CANCaseProtocolError(Exception):
    """Malformed, mismatched, partial or coalesced firmware reply."""


def _is_usb_timeout(exc):
    if getattr(exc, "errno", None) in (60, 110, 10060):
        return True
    if getattr(exc, "backend_error_code", None) in (60, 110, 10060):
        return True
    text = str(exc).lower()
    return "timed out" in text or "timeout" in text


def _generic_payload(reply, op, payload_len=None):
    if reply is None or len(reply) < 16:
        raise CANCaseProtocolError("short generic reply")
    if reply[:2] != b"\x90\x00" or reply[2] != 0:
        raise CANCaseProtocolError("generic marker/status mismatch")
    if struct.unpack_from("<H", reply, 4)[0] != op:
        raise CANCaseProtocolError("generic op-echo mismatch")
    declared = struct.unpack_from("<I", reply, 12)[0]
    if len(reply) != 16 + declared:
        raise CANCaseProtocolError("generic declared-length mismatch")
    if payload_len is not None and declared != payload_len:
        raise CANCaseProtocolError("unexpected generic payload length")
    return reply[16:]


def parse_ident_reply(reply):
    payload = _generic_payload(reply, 0x33)
    if not payload:
        raise CANCaseProtocolError("empty ident")
    return payload.decode("ascii", "strict")


def parse_diag_reply(reply):
    payload = _generic_payload(reply, 0x46, 42)
    tx_count, rx_count, busoff_count = struct.unpack_from("<III", payload, 4)
    last_tx_rc = struct.unpack_from("<i", payload, 19)[0]
    return {
        "err": payload[3],
        "tx_count": tx_count,
        "rx_count": rx_count,
        "busoff_count": busoff_count,
        "last_tx_rc": last_tx_rc,
        "fw_state": payload[24],
        "txerr": payload[26],
        "rxerr": payload[27],
        "overrun_count": struct.unpack_from("<I", payload, 38)[0],
        "ring_head": payload[16],
        "ring_tail": payload[17],
        "ring_used": payload[18],
    }


def parse_records(records):
    """Validate a complete OP21 batch before any consumer sees it."""
    parsed = []
    for raw in records:
        if len(raw) != RECORD_LEN:
            raise CANCaseProtocolError("OP21 record length != 20")
        tick, ch, ext, rtr, dlc, cid = struct.unpack_from("<IBBBBI", raw, 0)
        if ch not in (0, 1):
            raise CANCaseProtocolError("invalid record channel %d" % ch)
        if ext > 1 or rtr > 1 or dlc > 8:
            raise CANCaseProtocolError("invalid OP21 ext/rtr/dlc")
        if (not ext and cid > 0x7FF) or (ext and cid > 0x1FFFFFFF):
            raise CANCaseProtocolError("CAN arbitration ID out of range")
        parsed.append({
            "tick": tick,
            "channel": ch,
            "extended": bool(ext),
            "remote": bool(rtr),
            "dlc": dlc,
            "id": cid,
            "data": bytes(raw[12:12 + dlc]),
        })
    return parsed


class PyUSBAdapter:
    """Minimal pyusb-compatible, config-1-only and no-detach USB adapter."""

    def __init__(self, open_timeout_s=10.0):
        self._open_timeout_s = open_timeout_s
        self._dev = None

    @property
    def _device(self):
        if self._dev is None:
            raise CanOperationError("USB adapter is not open")
        return self._dev

    def open(self):
        deadline = time.monotonic() + self._open_timeout_s
        last_error = None
        while True:
            dev = usb.core.find(idVendor=VID, idProduct=PID)
            if dev is not None:
                try:
                    if dev.is_kernel_driver_active(0):
                        raise CanInitializationError(
                            "active kernel driver on CANcase interface 0; "
                            "unload it and power-cycle, no detach is attempted")
                except NotImplementedError:
                    if os.name != "nt":
                        raise CanInitializationError(
                            "cannot determine kernel-driver state") from None
                cfg = dev.get_active_configuration()
                if cfg is None or cfg.bConfigurationValue != 1:
                    active = None if cfg is None else cfg.bConfigurationValue
                    raise CanInitializationError(
                        "active USB config %r != 1; power-cycle into boot "
                        "code, set_configuration is forbidden" % active)
                try:
                    usb.util.claim_interface(dev, 0)
                    self._dev = dev
                    return
                except usb.core.USBError as exc:
                    last_error = exc
            if time.monotonic() >= deadline:
                raise CanInitializationError(
                    "CANcase XL not claimable in config 1: %s" % last_error)
            time.sleep(0.25)

    def close(self):
        if self._dev is not None:
            usb.util.dispose_resources(self._dev)
            self._dev = None

    def write(self, ep, data, timeout):
        written = self._device.write(ep, data, timeout=timeout)
        if written != len(data):
            raise CanOperationError("short USB OUT write %d/%d" %
                                    (written, len(data)))
        return written

    def read(self, ep, size, timeout):
        return self._device.read(ep, size, timeout=timeout)

    def ctrl_transfer(self, *args, **kwargs):
        return self._device.ctrl_transfer(*args, **kwargs)

    def get_active_configuration(self):
        return self._device.get_active_configuration()

    def is_kernel_driver_active(self, interface):
        return self._device.is_kernel_driver_active(interface)


class CANCaseTransport:
    """Serialized boot/runtime transport around one USB adapter."""

    def __init__(self, adapter, image, bitrate, channel, *, loader=fwloader,
                 auto_load=True, poll_timeout_ms=30, poll_interval_s=0.002):
        self.adapter = adapter
        self.image = Path(image)
        self.bitrate = bitrate
        self.channel = channel
        self.loader = loader
        self.auto_load = auto_load
        self.poll_timeout_ms = poll_timeout_ms
        self.poll_interval_s = poll_interval_s
        self._io_lock = threading.RLock()
        self._pump = None
        self._pump_write_timeout_ms = 200
        self._needs_quarantine = False
        self._awaiting_op21_resync = False
        self._runtime = False
        self.last_diag = None
        self.last_ident = None
        self.loaded_image = False
        self.stats = {
            "idle_polls": 0,
            "timeout_events": 0,
            "transport_errors": 0,
            "rx_frames": 0,
            "tx_frames": 0,
            "late_records": 0,
            "other_channel_records": 0,
        }

    @contextmanager
    def _io_deadline(self, deadline):
        if deadline is None:
            with self._io_lock:
                yield
            return
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not self._io_lock.acquire(timeout=remaining):
            raise TimeoutError("USB lock deadline exceeded")
        try:
            yield
        finally:
            self._io_lock.release()

    def _drain(self, duration_s):
        deadline = time.monotonic() + duration_s
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            try:
                self.adapter.read(EP_IN, REPLY_CAP,
                                  timeout=max(1, min(50, int(remaining * 1000))))
            except usb.core.USBError as exc:
                if _is_usb_timeout(exc):
                    return
                raise

    def _quarantine_locked(self, deadline=None):
        """Best-effort byte quarantine; never proves the endpoint is quiet.

        _awaiting_op21_resync remains set until a valid current-ID OP21
        reply. Generic OUT stays blocked and a late old OP21 ID fails closed.
        """
        if not self._needs_quarantine:
            return
        quarantine_deadline = time.monotonic() + 0.020
        if deadline is not None:
            quarantine_deadline = min(quarantine_deadline, deadline)
        for _ in range(8):
            remaining = quarantine_deadline - time.monotonic()
            if remaining <= 0:
                break
            try:
                chunk = self.adapter.read(
                    EP_IN, REPLY_CAP,
                    timeout=max(1, min(5, int(remaining * 1000))))
                if not chunk:
                    break
            except usb.core.USBError as exc:
                if _is_usb_timeout(exc):
                    break
                raise
        else:
            raise CANCaseProtocolError("quarantine drain bound reached")
        if deadline is not None and time.monotonic() >= deadline:
            raise TimeoutError("quarantine deadline exceeded")
        if self._pump is not None:
            self._pump.abort()  # never catch up an ACK after quarantine
        self._needs_quarantine = False

    def _require_config1(self):
        cfg = self.adapter.get_active_configuration()
        active = None if cfg is None else cfg.bConfigurationValue
        if active != 1:
            raise CanInitializationError(
                "active USB config %r != 1 after load/start" % active)

    def _send_op(self, op, payload=b"", *, read_timeout_ms=200,
                 reply_budget_s=1.0, deadline=None):
        """One fail-closed generic 0x90 command/reply exchange."""
        with self._io_deadline(deadline):
            self._quarantine_locked(deadline)
            if self._awaiting_op21_resync:
                raise CANCaseProtocolError(
                    "valid current-ID OP21 resync required before generic OUT")
            reply_deadline = time.monotonic() + reply_budget_s
            if deadline is not None:
                reply_deadline = min(reply_deadline, deadline)
            remaining = reply_deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("generic op 0x%02x deadline before OUT" % op)
            cmd = struct.pack("<HHI", op, 0, len(payload)) + payload
            self.adapter.write(EP_OUT, cmd,
                               timeout=max(1, min(200, int(remaining * 1000))))
            buf = bytearray()
            while True:
                remaining = reply_deadline - time.monotonic()
                if remaining <= 0:
                    if buf:
                        raise CANCaseProtocolError(
                            "partial generic reply: %d B" % len(buf))
                    raise TimeoutError("generic op 0x%02x timeout" % op)
                try:
                    chunk = self.adapter.read(
                        EP_IN, REPLY_CAP - len(buf),
                        timeout=max(1, min(read_timeout_ms,
                                           int(remaining * 1000))))
                except usb.core.USBError as exc:
                    if _is_usb_timeout(exc):
                        if buf:
                            raise CANCaseProtocolError(
                                "partial generic reply: %d B" % len(buf)) from exc
                        raise TimeoutError("generic op 0x%02x timeout" % op) from exc
                    raise
                buf.extend(chunk)
                if len(buf) > REPLY_CAP:
                    raise CANCaseProtocolError("generic reply exceeds 512 B")
                if len(buf) >= 2 and buf[:2] != b"\x90\x00":
                    raise CANCaseProtocolError("generic marker mismatch")
                if len(buf) >= 16:
                    rop = struct.unpack_from("<H", buf, 4)[0]
                    rlen = struct.unpack_from("<I", buf, 12)[0]
                    if rop != op or rlen > REPLY_CAP - 16:
                        raise CANCaseProtocolError("generic op/length mismatch")
                    total = 16 + rlen
                    if len(buf) > total:
                        raise CANCaseProtocolError("trailing/coalesced bytes")
                    if len(buf) == total:
                        return bytes(buf)

    def _ident_with_retries(self, attempts=4):
        last = None
        for attempt in range(attempts):
            try:
                return parse_ident_reply(self._send_op(
                    0x33, read_timeout_ms=200, reply_budget_s=1.0))
            except (CANCaseProtocolError, TimeoutError, usb.core.USBError) as exc:
                last = exc
                if attempt + 1 < attempts:
                    self._drain(0.05)
                    time.sleep(0.05)
        raise CanInitializationError("runtime ident failed: %r" % last)

    def open(self):
        image = self.image.read_bytes()
        md5 = hashlib.md5(image).hexdigest()
        if md5 != EXPECTED_MD5:
            raise CanInitializationError(
                "FW MD5 %s != required %s" % (md5, EXPECTED_MD5))
        self.adapter.open()
        try:
            self._drain(0.05)
            mode = self.loader.query_identity(self.adapter)
            if mode == "boot":
                if not self.auto_load:
                    raise CanInitializationError(
                        "boot code found but auto_load=False")
                self.loader.identity_41(self.adapter)
                self.loader.download(self.adapter, image)
                self.loader.start(self.adapter)
                self.loaded_image = True
                self._drain(0.2)
            elif mode != "firmware":
                raise CanInitializationError("boot identity query failed: %r" % mode)

            self._require_config1()
            ident = self._ident_with_retries()
            if ident != EXPECTED_IDENT:
                raise CanInitializationError(
                    "FW ident %r != %r" % (ident, EXPECTED_IDENT))
            self.last_ident = ident
            self._pump = PeekAckPump(self._pump_write, self._pump_read)
            reply = self._send_op(
                0x25, struct.pack("<IIB", self.bitrate, 0, self.channel),
                read_timeout_ms=500, reply_budget_s=2.0)
            if _generic_payload(reply, 0x25, 1) != b"\0":
                raise CanInitializationError("op25 config/start rejected")
            self._runtime = True
        except Exception:
            self.adapter.close()
            raise

    def _pump_write(self, cmd):
        return self.adapter.write(EP_OUT, cmd,
                                  timeout=self._pump_write_timeout_ms)

    def _pump_read(self, timeout_ms):
        try:
            return bytes(self.adapter.read(EP_IN, REPLY_CAP,
                                           timeout=timeout_ms))
        except usb.core.USBError as exc:
            if _is_usb_timeout(exc):
                raise TimeoutError() from exc
            raise

    def poll_once(self, deliver, *, timeout_ms=None, attempts=3, deadline=None):
        with self._io_deadline(deadline):
            if not self._runtime or self._pump is None:
                raise CanOperationError("transport is not running")
            self._quarantine_locked(deadline)
            if deadline is not None:
                remaining_ms = int((deadline - time.monotonic()) * 1000)
                if remaining_ms <= 0:
                    raise TimeoutError("OP21 deadline before OUT")
                # Reserve retry backoff and the trailing read inside the budget.
                timeout_ms = max(1, min(
                    self.poll_timeout_ms,
                    (remaining_ms - (2 * (attempts - 1) + 1)) // attempts))
            elif timeout_ms is None:
                timeout_ms = self.poll_timeout_ms
            if deadline is not None:
                # Share each attempt's budget between OUT write and IN read.
                timeout_ms = max(1, timeout_ms // 2)
                self._pump_write_timeout_ms = timeout_ms
            else:
                self._pump_write_timeout_ms = 200
            try:
                reply = self._pump.poll(
                    timeout_ms=max(1, min(self.poll_timeout_ms, timeout_ms)),
                    attempts=attempts,
                    backoff_s=0.002,
                    max_records=16,
                    deliver=deliver,
                    trailing_timeout_ms=1,
                )
            except PeekAckTimeout:
                self._needs_quarantine = True
                self._awaiting_op21_resync = True
                raise
            self._awaiting_op21_resync = False
            if reply.n == 0:
                self.stats["idle_polls"] += 1
            return reply.n

    def send_message(self, msg, timeout=None, deadline=None):
        if msg.is_fd:
            raise CanInterfaceNotImplementedError("CAN FD is unsupported")
        if msg.is_error_frame:
            raise ValueError("error frames cannot be sent")
        if msg.channel is not None and msg.channel != self.channel:
            raise ValueError("message channel != bus channel")
        if msg.arbitration_id < 0:
            raise ValueError("negative arbitration ID")
        if ((msg.is_extended_id and msg.arbitration_id > 0x1FFFFFFF) or
                (not msg.is_extended_id and msg.arbitration_id > 0x7FF)):
            raise ValueError("arbitration ID exceeds classical CAN width")
        if timeout is not None and timeout < 0:
            raise ValueError("negative send timeout")
        dlc = msg.dlc
        data = bytes(msg.data)
        if dlc < 0 or dlc > 8 or (not msg.is_remote_frame and len(data) != dlc):
            raise ValueError("classic CAN requires dlc == len(data) <= 8")
        if msg.is_remote_frame and data:
            raise ValueError("remote frame must not carry data")
        payload = struct.pack(
            "<BBBBI8s", int(msg.is_extended_id), int(msg.is_remote_frame),
            dlc, self.channel, msg.arbitration_id, data.ljust(8, b"\0"))
        if deadline is None and timeout is not None:
            deadline = time.monotonic() + timeout
        budget = 1.0 if timeout is None else max(0.001, timeout)
        reply = self._send_op(0x23, payload, read_timeout_ms=200,
                              reply_budget_s=budget, deadline=deadline)
        if _generic_payload(reply, 0x23, 1) != b"\0":
            raise CanOperationError("op23 parse rejected")
        self.stats["tx_frames"] += 1

    def read_diag(self):
        return parse_diag_reply(self._send_op(0x46, bytes([self.channel])))

    def close(self, deliver_late, *, quarantine=False):
        error = None
        with self._io_lock:
            try:
                if quarantine:
                    if self._pump is not None:
                        self._pump.abort()
                    self._needs_quarantine = False
                    self._awaiting_op21_resync = False
                elif self._runtime:
                    if self._pump is None:
                        raise CanOperationError("missing OP21 pump at close")
                    self._quarantine_locked()
                    self._pump_write_timeout_ms = 200
                    self._pump.drain_until_empty(
                        max_rounds=34,
                        timeout_ms=self.poll_timeout_ms,
                        attempts=3,
                        backoff_s=0.002,
                        deliver=deliver_late,
                        trailing_timeout_ms=1,
                    )
                    self._awaiting_op21_resync = False
                    self.last_diag = self.read_diag()
                    ident = self._ident_with_retries()
                    if ident != EXPECTED_IDENT:
                        raise CanOperationError("final ident mismatch: %r" % ident)
                    self.last_ident = ident
                    cfg = self.adapter.get_active_configuration()
                    if cfg is None or cfg.bConfigurationValue != 1:
                        raise CanOperationError("final USB config != 1")
            except Exception as exc:
                error = exc
            finally:
                self._runtime = False
                self.adapter.close()
        if error is not None:
            raise CanOperationError("CANcase close failed: %s" % error) from error


class CANCaseBus(can.BusABC):
    """python-can BusABC using the openfw v0.21 config-1 Peek+ACK transport."""

    def __init__(self, channel=0, bitrate=500000, *, image=DEFAULT_IMAGE,
                 adapter=None, adapter_factory=PyUSBAdapter, loader=fwloader,
                 auto_load=True, receive_own_messages=False,
                 poll_timeout_ms=30, poll_interval_s=0.002,
                 can_filters=None, **kwargs):
        if receive_own_messages:
            raise CanInterfaceNotImplementedError(
                "receive_own_messages=True is unsupported")
        if kwargs.get("timing") is not None or kwargs.get("fd"):
            raise CanInterfaceNotImplementedError(
                "custom timing and CAN FD are unsupported")
        if kwargs.get("listen_only"):
            raise CanInterfaceNotImplementedError("listen_only is unsupported")
        if channel not in (0, 1):
            raise ValueError("channel must be 0 or 1")
        if not isinstance(bitrate, int) or not 1000 <= bitrate <= 1000000:
            raise ValueError("bitrate must be an int in 1000..1000000")
        if not 1 <= poll_timeout_ms <= 1000 or poll_interval_s < 0:
            raise ValueError("invalid poll timing")

        self.channel = channel
        self.channel_info = "CANcase XL openfw v0.21 channel %d" % channel
        self._can_protocol = can.CanProtocol.CAN_20
        self._is_shutdown = True
        self._accepting = False
        self._opened = False
        self._closed_once = False
        self._failed = False
        self._periodic_tasks = []
        self._filters = None
        self._queue = deque()
        self._queue_lock = threading.RLock()
        self._io_lock = threading.RLock()
        self._shutdown_lock = threading.Lock()
        self._late_messages = []
        self._other_channel_messages = []
        self._close_error = None
        self._transport = CANCaseTransport(
            adapter if adapter is not None else adapter_factory(),
            image, bitrate, channel, loader=loader, auto_load=auto_load,
            poll_timeout_ms=poll_timeout_ms, poll_interval_s=poll_interval_s)
        try:
            self.open()
            super().__init__(channel, can_filters=can_filters, **kwargs)
            self._accepting = True
        except Exception:
            self._accepting = False
            if self._opened:
                self._transport.close(self._deliver_late, quarantine=True)
                self._opened = False
            raise

    @property
    def stats(self):
        result = dict(self._transport.stats)
        with self._queue_lock:
            result["queued_messages"] = len(self._queue)
            result["late_messages"] = len(self._late_messages)
            result["other_channel_messages"] = len(self._other_channel_messages)
        return result

    @property
    def last_diag(self):
        return self._transport.last_diag

    @property
    def last_ident(self):
        return self._transport.last_ident

    @property
    def late_messages(self):
        with self._queue_lock:
            return tuple(self._late_messages)

    @property
    def other_channel_messages(self):
        with self._queue_lock:
            return tuple(self._other_channel_messages)

    @property
    def close_error(self):
        return self._close_error

    def open(self):
        if self._opened:
            return
        if self._closed_once or self._close_error is not None:
            raise CanOperationError("a closed CANCaseBus cannot be reopened")
        self._transport.open()
        self._opened = True

    def _ensure_active(self):
        if not self._opened or not self._accepting or self._failed:
            raise CanOperationError("CANCaseBus is not active")

    def _messages_from_records(self, records):
        parsed = parse_records(records)
        return [can.Message(
            timestamp=time.time(),
            arbitration_id=rec["id"],
            is_extended_id=rec["extended"],
            is_remote_frame=rec["remote"],
            dlc=rec["dlc"],
            data=rec["data"],
            is_fd=False,
            is_rx=True,
            channel=rec["channel"],
        ) for rec in parsed]

    def _deliver(self, records):
        # Validate the complete batch first; only then make it consumer-visible.
        messages = self._messages_from_records(records)
        target = [msg for msg in messages if msg.channel == self.channel]
        other = [msg for msg in messages if msg.channel != self.channel]
        with self._queue_lock:
            self._queue.extend(target)
            # The FW ring is shared. Preserve other-channel frames explicitly
            # instead of failing the batch or ACKing an unreported discard.
            self._other_channel_messages.extend(other)
        self._transport.stats["rx_frames"] += len(target)
        self._transport.stats["other_channel_records"] += len(other)

    def _deliver_late(self, records):
        messages = self._messages_from_records(records)
        with self._queue_lock:
            self._late_messages.extend(messages)
        self._transport.stats["late_records"] += len(messages)

    def _recv_internal(self, timeout=None):
        started = time.monotonic()
        deadline = None if timeout is None else started + timeout
        while True:
            self._ensure_active()
            with self._queue_lock:
                if self._queue:
                    return self._queue.popleft(), False
            if timeout == 0:
                return None, False
            remaining = None if deadline is None else deadline - time.monotonic()
            if remaining is not None and remaining <= 0:
                return None, False
            try:
                self._transport.poll_once(self._deliver, deadline=deadline)
            except PeekAckTimeout:
                self._transport.stats["timeout_events"] += 1
            except TimeoutError:
                return None, False  # caller's absolute budget (incl. locks) expired
            except (PeekAckReplyError, CANCaseProtocolError, ValueError,
                    usb.core.USBError, CanOperationError) as exc:
                self._transport.stats["transport_errors"] += 1
                self._failed = True
                raise CanOperationError("CANcase RX failed: %s" % exc) from exc
            if timeout is None:
                time.sleep(self._transport.poll_interval_s)
            else:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return None, False
                time.sleep(min(self._transport.poll_interval_s, remaining))

    def _send_with_deadline(self, msg, deadline):
        self._ensure_active()
        try:
            self._transport.send_message(msg, deadline=deadline)
        except TimeoutError as exc:
            self._transport.stats["transport_errors"] += 1
            self._failed = True
            raise CanTimeoutError("CANcase TX timeout: %s" % exc) from exc
        except CanOperationError:
            self._transport.stats["transport_errors"] += 1
            self._failed = True
            raise
        except (CANCaseProtocolError, usb.core.USBError) as exc:
            self._transport.stats["transport_errors"] += 1
            self._failed = True
            raise CanOperationError("CANcase TX failed: %s" % exc) from exc

    def send(self, msg, timeout=None):
        if timeout is not None and timeout < 0:
            raise ValueError("negative send timeout")
        deadline = None if timeout is None else time.monotonic() + timeout
        if deadline is None:
            with self._io_lock:
                self._send_with_deadline(msg, None)
            return
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not self._io_lock.acquire(timeout=remaining):
            raise CanTimeoutError("CANcase TX lock deadline exceeded")
        try:
            self._send_with_deadline(msg, deadline)
        finally:
            self._io_lock.release()

    def read_diag(self):
        with self._io_lock:
            self._ensure_active()
            return self._transport.read_diag()

    def shutdown(self):
        # Do not hold the USB lock while joining periodic sender threads.
        with self._shutdown_lock:
            with self._io_lock:
                if self._is_shutdown and not self._opened:
                    return
                self._accepting = False
            super().shutdown()
            with self._io_lock:
                if not self._opened:
                    return
                # Wait for an in-flight poll, then preserve every unreturned
                # message publicly instead of silently dropping the queue.
                with self._transport._io_lock:
                    with self._queue_lock:
                        self._late_messages.extend(self._queue)
                        self._queue.clear()
                    try:
                        self._transport.close(
                            self._deliver_late, quarantine=self._failed)
                    except CanOperationError as exc:
                        self._close_error = str(exc)
                        raise
                    finally:
                        self._opened = False
                        self._closed_once = True

    close = shutdown


# Register for can.Bus(interface="cancase") after importing this module.
def register():
    from can.interfaces import BACKENDS
    BACKENDS["cancase"] = (__name__, "CANCaseBus")


register()
CACaseBus = CANCaseBus  # Backwards-compatible spelling used in early notes.
