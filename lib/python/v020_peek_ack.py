"""openfw v0.20 OP 0x21 Peek+ACK codec and bounded host pump.

Wire format (little endian):
  OUT:   standard 8 B command header + {u32 request_id, u32 ack_request_id,
         u8 max_records}; total 17 B.
  IN:    {u16 0x00a1, u16 errcode, u32 request_id, u8 n, n * 20 B records};
         total 9 + n*20 B.  OP 0x21 deliberately has no 0x90/16 B header.

The pump keeps exactly one outstanding request.  Every OUT attempt uses a
fresh nonzero request_id and ACKs only the last completely received *and*
processed reply.  A zero-byte read timeout is retried with a short bounded
backoff.  Partial, late/mismatched, trailing/coalesced or malformed replies
are fail-closed errors and never update the ACK state.
"""

from dataclasses import dataclass
import struct
import threading
import time

OP_RX_POLL = 0x21
OP_RX_REPLY = OP_RX_POLL | 0x80
CMD_HDR_LEN = 8
CMD_PAYLOAD_LEN = 9
CMD_LEN = CMD_HDR_LEN + CMD_PAYLOAD_LEN
REPLY_HDR_LEN = 9
RECORD_LEN = 20
MAX_RECORDS = 16
REPLY_CAP = 512
REPLY_MAX = REPLY_HDR_LEN + MAX_RECORDS * RECORD_LEN
DEFAULT_TIMEOUT_MS = 30
DEFAULT_ATTEMPTS = 3
DEFAULT_BACKOFF_S = 0.002


class PeekAckError(Exception):
    """Base class for protocol and transport-timeout failures."""


class PeekAckTimeout(PeekAckError):
    """All bounded attempts ended with a zero-byte read timeout."""

    def __init__(self, attempts, last_request_id):
        self.attempts = attempts
        self.last_request_id = last_request_id
        super().__init__(
            "OP21 got=0 after %d attempts (last request_id=%d)" %
            (attempts, last_request_id))


class PeekAckReplyError(PeekAckError):
    """Malformed, partial, mismatched or coalesced reply; fail closed."""


@dataclass(frozen=True)
class RxReply:
    request_id: int
    records: tuple
    raw: bytes

    @property
    def n(self):
        return len(self.records)


def _u32(value, name):
    if not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
        raise ValueError("%s must be u32" % name)
    return value


def _max_records(value):
    if not isinstance(value, int) or not 0 <= value <= MAX_RECORDS:
        raise ValueError("max_records must be in 0..16")
    return value


def build_request(request_id, ack_request_id, max_records=MAX_RECORDS):
    request_id = _u32(request_id, "request_id")
    ack_request_id = _u32(ack_request_id, "ack_request_id")
    max_records = _max_records(max_records)
    if request_id == 0:
        raise ValueError("request_id=0 is reserved")
    return (struct.pack("<HHI", OP_RX_POLL, 0, CMD_PAYLOAD_LEN) +
            struct.pack("<IIB", request_id, ack_request_id, max_records))


def build_reply(request_id, records=(), errcode=0):
    """Codec counterpart used by fake devices and offline vector tests."""
    request_id = _u32(request_id, "request_id")
    records = tuple(bytes(record) for record in records)
    if len(records) > MAX_RECORDS or any(len(r) != RECORD_LEN for r in records):
        raise ValueError("invalid OP21 record count/layout")
    if not isinstance(errcode, int) or not 0 <= errcode <= 0xFFFF:
        raise ValueError("errcode must be u16")
    return (struct.pack("<HHI", OP_RX_REPLY, errcode, request_id) +
            bytes([len(records)]) + b"".join(records))


def inspect_reply(buf, expected_request_id, max_records=MAX_RECORDS):
    """Return expected total length once the 9 B header is available.

    Header errors are raised immediately.  The caller still has to reject
    trailing bytes and require exactly the returned length.  A re-emitted
    stage may contain more records than a newly lowered max_records value.
    """
    max_records = _max_records(max_records)
    if len(buf) < REPLY_HDR_LEN:
        return None
    op, errcode, request_id = struct.unpack_from("<HHI", buf, 0)
    if op != OP_RX_REPLY:
        raise PeekAckReplyError(
            "OP21 opcode mismatch: 0x%04x instead of 0x%04x" %
            (op, OP_RX_REPLY))
    if errcode != 0:
        raise PeekAckReplyError("OP21 firmware errcode=%d" % errcode)
    if request_id != expected_request_id:
        raise PeekAckReplyError(
            "OP21 request_id mismatch: got %d, expected %d" %
            (request_id, expected_request_id))
    n = buf[8]
    # max_records begrenzt nur einen NEUEN Peek. Bei einem Retry darf die
    # FW einen aelteren, groesseren Stage unveraendert re-emittieren; die
    # verbindliche Wire-Grenze ist daher weiterhin MAX_RECORDS, nicht der
    # aktuell angefragte Wert.
    if n > MAX_RECORDS:
        raise PeekAckReplyError("OP21 n=%d exceeds 16" % n)
    return REPLY_HDR_LEN + n * RECORD_LEN


def parse_reply(buf, expected_request_id, max_records=MAX_RECORDS):
    raw = bytes(buf)
    expected = inspect_reply(raw, expected_request_id, max_records)
    if expected is None:
        raise PeekAckReplyError("OP21 partial header: got=%d" % len(raw))
    if len(raw) != expected:
        raise PeekAckReplyError(
            "OP21 length mismatch/trailing bytes: got=%d expected=%d" %
            (len(raw), expected))
    n = raw[8]
    records = tuple(raw[REPLY_HDR_LEN + k * RECORD_LEN:
                         REPLY_HDR_LEN + (k + 1) * RECORD_LEN]
                    for k in range(n))
    return RxReply(expected_request_id, records, raw)


class PeekAckPump:
    """Bounded OP21 pump over two callables: write(bytes), read(timeout_ms).

    read() returns the next bytes chunk and raises TimeoutError (or returns
    b"") when no bytes arrived.  deliver(records) runs before the reply becomes
    ACK-able.  Without deliver=, a nonempty reply stays outstanding until the
    consumer calls ack(); n=0 is safe to ACK immediately.  A short trailing
    read rejects split coalesced bytes before delivery.
    """

    def __init__(self, write, read, *, sleep=time.sleep):
        self._write = write
        self._read = read
        self._sleep = sleep
        self._lock = threading.RLock()
        self.next_request_id = 0
        self.outstanding_id = None
        self.last_complete_id = None
        self.retry_count = 0

    @property
    def ack_request_id(self):
        return self.last_complete_id if self.last_complete_id is not None else 0

    def _alloc_request_id(self):
        request_id = (self.next_request_id + 1) & 0xFFFFFFFF
        if request_id == 0:
            request_id = 1
        self.next_request_id = request_id
        self.outstanding_id = request_id
        return request_id

    def ack(self, reply):
        """Make a completely processed reply ACK-able exactly once."""
        with self._lock:
            if self.outstanding_id is None:
                if self.last_complete_id == reply.request_id:
                    return
                raise PeekAckError("OP21 ACK without outstanding request")
            if reply.request_id != self.outstanding_id:
                raise PeekAckError(
                    "OP21 ACK ID mismatch: reply=%d outstanding=%d" %
                    (reply.request_id, self.outstanding_id))
            self.last_complete_id = reply.request_id
            self.outstanding_id = None
            self.retry_count = 0

    def abort(self):
        """Abandon host correlation without ACK, only after quarantine.

        This never advances last_complete_id.  It is required after a
        consumer/validation failure before a fresh OUT may be issued.
        """
        with self._lock:
            self.outstanding_id = None

    def poll(self, **kwargs):
        """Serialised public entry point; exactly one OUT/IN exchange."""
        with self._lock:
            return self._poll_locked(**kwargs)

    def _poll_locked(self, *, timeout_ms=DEFAULT_TIMEOUT_MS,
                     attempts=DEFAULT_ATTEMPTS, backoff_s=DEFAULT_BACKOFF_S,
                     max_records=MAX_RECORDS, deliver=None,
                     trailing_timeout_ms=1):
        if self.outstanding_id is not None:
            raise PeekAckError(
                "OP21 reply %d requires consumer ack/abort before next poll" %
                self.outstanding_id)
        if not isinstance(attempts, int) or attempts < 1:
            raise ValueError("attempts must be >= 1")
        max_records = _max_records(max_records)
        last_request_id = self.outstanding_id

        for attempt in range(attempts):
            request_id = self._alloc_request_id()
            last_request_id = request_id
            request = build_request(request_id, self.ack_request_id, max_records)
            try:
                written = self._write(request)
                if isinstance(written, int) and written != len(request):
                    raise PeekAckError(
                        "OP21 short OUT write: %d/%d B" %
                        (written, len(request)))
            except Exception:
                self.outstanding_id = None
                raise

            buf = bytearray()
            while True:
                try:
                    chunk = self._read(timeout_ms)
                except TimeoutError:
                    chunk = b""
                if not chunk:
                    if buf:
                        self.outstanding_id = None
                        raise PeekAckReplyError(
                            "OP21 partial reply timeout: got=%d" % len(buf))
                    break  # zero-byte timeout: safe bounded retry

                buf.extend(chunk)
                if len(buf) > REPLY_CAP:
                    self.outstanding_id = None
                    raise PeekAckReplyError("OP21 reply exceeds 512 B")
                try:
                    expected = inspect_reply(buf, request_id, max_records)
                except PeekAckReplyError:
                    self.outstanding_id = None
                    raise
                if expected is not None and len(buf) > expected:
                    self.outstanding_id = None
                    raise PeekAckReplyError(
                        "OP21 trailing/coalesced bytes: got=%d expected=%d" %
                        (len(buf), expected))
                if expected is not None and len(buf) == expected:
                    reply = parse_reply(buf, request_id, max_records)
                    # A short packet can end exactly at the expected length
                    # while invalid trailing bytes are already queued for the
                    # next read.  Check once before delivery or ACK.
                    try:
                        trailing = self._read(trailing_timeout_ms)
                    except TimeoutError:
                        trailing = b""
                    except Exception:
                        self.outstanding_id = None
                        raise
                    if trailing:
                        self.outstanding_id = None
                        raise PeekAckReplyError(
                            "OP21 split trailing/coalesced bytes: +%d B" %
                            len(trailing))
                    if deliver is not None:
                        deliver(reply.records)
                    # Nonempty replies remain un-ACKed until the consumer
                    # calls ack() or supplies deliver=.  Empty replies are
                    # safe to ACK immediately.
                    if deliver is not None or reply.n == 0:
                        self.ack(reply)
                    return reply

            self.retry_count += 1
            if attempt + 1 < attempts and backoff_s:
                self._sleep(backoff_s)

        self.outstanding_id = None
        raise PeekAckTimeout(attempts, last_request_id)

    def drain_until_empty(self, *, max_rounds=34, **poll_kwargs):
        """ACK/drain through a confirmed n=0 reply before a final other op.

        max_records=0 is forbidden here: its n=0 only means "zero requested",
        not "ring empty".  Nonempty replies also require deliver=; silently
        discarding them and ACKing the next poll is never allowed.
        """
        if poll_kwargs.get("max_records", MAX_RECORDS) == 0:
            raise ValueError("final drain requires max_records > 0")
        with self._lock:
            for _ in range(max_rounds):
                reply = self.poll(**poll_kwargs)
                if reply.n == 0:
                    return reply
                if poll_kwargs.get("deliver") is None:
                    raise PeekAckError(
                        "final drain refuses to discard nonempty reply; "
                        "deliver= is required")
        raise PeekAckError("OP21 staging did not reach n=0 within %d rounds" %
                           max_rounds)
