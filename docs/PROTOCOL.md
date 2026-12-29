# xlcan — wire protocol of the openfw firmware v0.21

This document describes the wire protocol implemented by the openfw
v0.21 sources (`op_dispatch.c`, `usb_transport.c`, `main.c`). xlcan v0.20
requires firmware >= 0.20; older OP 0x21 formats are intentionally incompatible. The USB transport facts are the proven v0.2
facts (end-to-end chain green 2026-12-19; transport logs 2026-12-20/21).
Current ops are documented below; superseded formats and compatibility
gates are retained only in section 6 (History). FW v0.14 moves configuration
from op 0x22 to op 0x25. Op 0x22 is reserved and must never be sent as a
host command. FW v0.15 additionally drains an active reply with at most
seven service passes before fetching another command; a still-active reply
defers the command fetch to the next poll. The 0.3 ms drain gate is
unchanged and also follows the final chunk of a multi-chunk reply, so the
next command cannot overtake that chunk. FW v0.16 bounds the RX drain to at
most 8 frames per channel and superloop pass (16 total across CH0/CH1), so a
sustained CAN flood cannot starve the USB service. The host test suite and
the host suites and two normal release builds without probe flags pass,
while hardware validation is pending.
Everything else belongs in CONCEPT.md under INTERPRETATION/OPEN.
FW v0.9 adds optional op 0x48, reports CAN error state in op 0x46 byte [3],
clears both error counters during reset-mode init, and aborts timed-out and
BUS-verdict TX completions after the poll window. Protocol/interface changes
require an identity version bump; different protocol behavior must never share
the same firmware identity. The explicitly reviewed 22:30 CMR.AT repair is an
exception to the general behavior-change bump rule and keeps identity v0.9.
FW v0.17 adds live post-start TEC/REC verification with a distinct
`can_init_rc=-2` failure and one final bounded RM-toggle escalation for an
otherwise persistent TX stall. Protocol/interface changes require an identity
version bump; different protocol behavior must never share the same firmware
identity. The development branch is `feat/fw-v0.17-legacy-port`; the image
uses v0.17.
FW v0.20 replaces OP 0x21 with Peek+ACK and request IDs. One staging slot
re-emits identical records until the matching ACK; only commit moves the RX
tail. An open stage protects its records from overwrite-oldest. Host retries
are bounded and use fresh request IDs; late/malformed/coalesced replies are
fail-closed. All other op formats and USB chunk timing remain unchanged.
FW v0.21 adds CH0/CH1 RX/TX/ERR LEDs on the proven halfword registers
`0x04000112`/`0x04000152`. Set uses 16-bit RMW-OR; a cooperative manager
clears after a 75 ms event-timestamped hold and performs no MMIO while idle.
Persistent error-passive/bus-off inhibits ERR clear. This changes no op format,
reply layout, USB/SJA pacing or protocol/frame `ltick`.

## 1. USB basics

| Fact | Value | Evidence |
|---|---|---|
| VID / PID | 0x1248 / 0x1001 | USB descriptor, all logs |
| Interface | 0 | attach logs |
| EP OUT (bulk) | 0x01 | transport logs |
| EP IN (bulk) | 0x81 | transport logs |
| Active config, boot code | 1 | loader, USB protocol facts |
| Active config, our firmware | 2 | attach line "config=2" of all runs |
| Full-speed, packet size | 64 B (BC_SEND chunk) | usb_transport.c |
| Firmware reply buffer | 512 B | usb_transport.c send_reply |

**Rules (proven, project record):**
- Config switching only on the BOOT CODE, and only asynchronously in a
  kernel-safe way (`usb_driver_set_configuration(udev, 2)`, kernel 7.0
  signature without the usb_driver parameter); the host-side loader
  proves this path (`open_device()` normalizes to config 2). On the
  RUNNING firmware: never set_configuration (wedged-device proof).
- Never op 0x66 or 0x10-0x66 (soft reboot = watchdog reset = RAM image
  gone).
- Drain the endpoint before the first command (e.g. 5x 512-byte reads
  with timeout), and likewise after a desync (2 idle reads).

## 2. Framing

Implementation note (bootcode disassembly `0x1014d04-0x1014d14`): the
`BC_RECV` output parameter is a ready flag (`1` = command pending, `0` =
none), **not** the total command length. Handlers validate the payload via
the header's `plen`; they must not compare the current
`usb_transport_poll()` return value with `8 + plen`.

**Command (host -> firmware), 8-byte header + payload:**

```
Offset 0: u16 op      LE
Offset 2: u16 0       (reserved, always 0)
Offset 4: u32 plen    LE (payload length)
Offset 8: plen bytes of payload
```

**Reply (firmware -> host), 16-byte header + payload (in <=64-byte USB
packets, BC_SEND chunks with drain-gate pacing ~0.3 ms):**

```
Offset  0: 0x90, 0x00          (magic marker)
Offset  2: u8 status           (0 = ok; 3 = reject, see op 0x50)
Offset  3: u8 pad              (0)
Offset  4: u16 op              LE (echo of the command)
Offset  6: u16 pad             (0)
Offset  8: u32 addr            LE
Offset 12: u32 len             LE (payload length)
Offset 16: len bytes of payload
```

**Read strategy (proven):** USB packets remain <=64 B, but the host reads
with the full remaining buffer capacity (up to 512 B) until `16 + len` is
complete; this avoids EOVERFLOW on a full 64-B packet. Check the first 4
bytes for the 0x90 marker (desync guard against garbage), the op echo
against the command sent, and a payload length that fits the 512-B buffer.
Total reply length <= 512 B.

**OP 0x21 exception since v0.20:** its reply uses the 9-byte Peek+ACK header
documented below, not this 16-byte 0x90 header. Every other op retains the
generic framing.

## 3. Ops

### op 0x33 — identity
- Command: plen = 0.
- Reply payload: ASCII string, e.g. `openfw cancase-openfw v0.21`.
- The boot code (config 1) answers `bootcode: cmd not implemented`
  -> a natural bind gate for the driver. xlcan v0.20 additionally requires
  a parseable firmware version >= 0.20 after the identity-prefix check.

### op 0x20 — REMOVED in FW v0.8
- The ASCII slcan TX handler and its parser/formatter were removed in
  firmware v0.8. New hosts must use op 0x23 binary TX.
- The historical op-0x20 wire format is retained in section 6 for readers
  of older captures and documentation.

### op 0x23 — binary TX
- Command payload: exactly 16 B; with the existing 8-byte command header
  the complete command is 8 + 16 = 24 B and therefore fits in one 64 B
  USB packet. (The separate reply header is 16 B.) All multi-byte fields
  are little-endian:

```
[0]     u8 ext       0 = standard 11-bit ID, 1 = extended 29-bit ID
[1]     u8 rtr       0 = data frame, 1 = RTR frame
[2]     u8 dlc       0..8; values above 8 are rejected with status 2
[3]     u8 channel   0 = CH0, 1 = CH1; values above 1 reject
[4..7]  u32 id       pure CAN ID, without EFF/RTR flag bits
[8..15] u8 data[8]   all eight bytes are present; dlc limits valid bytes
```

- Example payload for a standard frame with ID `0x123`, DLC 3 and data
  `DE AD BE` (the remaining five data bytes are zero):

```
00 00 03 00  23 01 00 00  DE AD BE 00 00 00 00 00
```

The same frame on CH1 changes only byte 3:

```
00 00 03 01  23 01 00 00  DE AD BE 00 00 00 00 00
```

- Reply payload: 1 status byte at reply offset 16: `0` = parsed/accepted,
  `2` = reject. The reply is sent before `can_send_frame()`; the real
  transmission result is reported through op 0x46 `last_tx_rc` for the
  selected channel. xlcan v0.9 uses this op for both netdevs.
- In the TX-completion branch, `can_send_frame()` waits after CMR for up to
  ten 1-ms polls for SR.TCS or SR.BS and then samples ECC before IR. The
  reply-first discipline is unchanged. `last_tx_rc` is now the completion
  result, not merely successful submission: `0` = TCS+TI with TEC < 128
  (REC does not affect the TX verdict),
  `-1` = invalid channel state, `-2` = TBS timeout before CMR, `-3` = no
  completion within the poll window, `-4` = BEI/bus error, `-5` = SR.BS,
  `-6` = TI without TCS or error-passive abort via TEC >= 128, never via REC.
  A `-3` timeout does not prove that no frame was sent. After saving the
  pre-abort trace, FW v0.17 issues CMR.AT when the poll window is exhausted
  with either a timeout (`-3`) or BUS verdict (`-4`) and no TCS/BS is present,
  then verifies `TBS=1 && TS=0` with up to ten 1-ms polls. If still locked,
  exactly one escalation performs CMR.AT, transceiver disable, a 50-ms wait,
  re-enable, and a second bounded verify. If still locked, one final RM
  toggle is permitted; RM must be left successfully before a third bounded
  verify. A toggle/exit failure skips that verify and enters the common
  failure stop (RM/STOPPED, or OFF if RM cannot be established). `rc` and
  `polls` retain the pre-heal verdict and no heal loop exists.
  OK, NOT_CONFIRMED, and bus-off branches do not issue this additional abort.
  A confirmed TCS+TI below TEC error-passive remains success even when BEI or
  REC>=128 is present (BEI can belong to RX or an earlier error); BEI is still
  decoded and counted as a bus-error event. TEC/REC are not written in Normal
  Mode; they are cleared during reset-mode initialization and op 0x24. Full
  init verifies both RM readbacks and permits one bounded RM retry. Since
  v0.17, TEC/REC are also read live after engine start; one bounded retry is
  allowed and a persistent mismatch reports `can_init_rc=-2` in op-0x46
  payload byte `[2]`. Failure stops with RM set and the transceiver disabled;
  OFF is the fallback if RM cannot be established. Automatic bus-off recovery
  records its result in the same diagnostic field.

### op 0x21 — RX Peek+ACK (v0.20)
- Command: standard 8 B header, `plen = 9`, then:

```
Offset  0: u32 request_id      LE (host-monotonic, nonzero)
Offset  4: u32 ack_request_id  LE (0 or unequal staging ID = no ACK)
Offset  8: u8  max_records     (0..16)
```

  Complete OUT length is 17 B. Every retry uses a fresh request ID and ACKs
  only the last completely received and processed reply.
- Reply: OP21-specific 9 B header, **no 0x90/16 B header**:

```
Offset 0: u16 0x00a1       LE (0x21 | 0x80)
Offset 2: u16 errcode      LE (0 = ok)
Offset 4: u32 request_id   LE (must equal the outstanding OUT ID)
Offset 8: u8  n            (0..16)
Offset 9: n records of 20 B; total length exactly 9 + n*20 B
```

- Each record remains:

```
Offset  0: u32 ltick   LE (firmware main-loop counter, about 1330 Hz)
Offset  4: u8  ch      (CAN_CH0 = 0, CAN_CH1 = 1)
Offset  5: u8  ext     (1 = 29-bit id)
Offset  6: u8  rtr     (1 = RTR)
Offset  7: u8  dlc     (0..8)
Offset  8: u32 id      LE (11/29 bit)
Offset 12: u8  data[8] (with dlc < 8 the rest is undefined/0)
```

- One staging slot holds up to `max_records`. Peek and send never move the
  ring tail. A matching ACK commits exactly that stage once; a new peek then
  starts the next stage. Re-emission without ACK returns identical records
  and updates only the staging/correlation ID to the new request ID.
  `max_records` limits only a new peek; a re-emitted older stage may be
  larger than a newly lowered limit.
- Empty ring replies immediately with `n=0`. Before a final other op, the
  host drains with `max_records > 0` through a confirmed `n=0` reply; `n=0`
  at `max_records=0` is not proof of an empty ring.
- Firmware ring: 16 slots (15 usable) shared by both channels. Normally the
  oldest is overwritten on overflow; while a stage is unacknowledged, new
  records are dropped instead so staged data cannot be overwritten. Non-ACKed
  stages consume no additional ring capacity.
- Host validation is fail-closed for wrong op/error/request ID, invalid n,
  partial replies and trailing/coalesced bytes. A short additional read
  rejects trailing bytes arriving in the next URB/read before delivery.
  Nonempty replies are ACKed only after consumer processing (`deliver=` or
  explicit `ack()`); final drain requires a consumer and never discards
  silently. Zero-byte timeouts are retried with short bounded backoff; they
  never update the ACK state.

### op 0x25 — configuration
- Command payload: exactly 9 B for xlcan v0.20:

```
[0..3] u32 bitrate LE  (0 selects the 500000 bit/s default)
[4..7] u32 flags LE
[8]    u8 channel      0 = CH0, 1 = CH1
```

  Flag bit 0 = listen-only; bit 1 = bus-off policy (`1` = AUTO firmware
  default, `0` = NOTIFY/host-controlled recovery via `restart-ms` or
  `restart`); bit 2 = loopback (MOD.STM plus CMR.SRR); bit 3 =
  triple-sampling (BTR1.SAM, only at bitrates up to 500 kbit/s).
- Only the selected channel is re-initialized (SJA1000 8 MHz, BTR0/BTR1
  derivation, acceptance mask 0xFFFFFFFF, and the selected bus-off policy).
  Re-initializing CH0 preserves the direction/warm-value registers of an
  active CH1; the original CH0-only sequence is unchanged when CH1 is off.
  A channel value above 1 is rejected without re-initializing either channel.
  xlcan v0.20 requests NOTIFY by clearing bit 1 for both channels.
- Reply payload: 1 result byte: `0` = ok, `1` = can_init_channel failed,
  `2` = invalid channel (header status stays 0).
- Op 0x25 replaces the former configuration op 0x22 in FW v0.14. Op 0x22
  is reserved and must not be used by hosts.

### op 0x22 — RESERVED
- **Reserviert, niemals als Host-Kommando senden.**
- Hosts must use op 0x25 for configuration and must never probe or send
  op 0x22 as a host command.

### op 0x46 — diagnostics
- Command: plen = 1 with payload `[0] = channel` (0 = CH0, 1 = CH1).
  A channel value above 1 receives a 1-byte status-2 reject reply.
- Reply payload: fixed 42 B; offsets are relative to the payload start.
  Channel-dependent values come from the selected channel:

```
[0]  hal_rc          [1]  restore_err     [2]  can_init_rc (selected channel)
[3]  u8 can_err      0 = below PASSIVE (ACTIVE/WARNING), 1 = PASSIVE, 2 = BUS-OFF
[4]  u32 tx_count    [8]  u32 rx_count    [12] u32 busoff_count (selected channel)
[16] u8 ring h       [17] u8 ring t      [18] u8 ring used (shared RX ring)
[19] s32 last_tx_rc  (completion result of the LAST can_send_frame)
[23] u8 hal raw      [24] u8 lifecycle state echo  [25] u8 selftest flag
[26] u8 txerr        [27] u8 rxerr       (SJA1000)
[28] u8 last_ecc     [29] u8 last_alc    (error snapshots)
[30..33] u32 bus_error_count LE
[34..37] u32 arb_lost_count LE
[38..41] u32 overrun_count LE
```

The complete reply is 16 + 42 = 58 B and fits in one 64 B USB chunk.
`can_init_rc` is a signed int8: `-1` is the generic init failure and `-2`
means that live TEC/REC verification after engine start still failed after
its single bounded retry. The ECC/ALC values are snapshots taken when an
error IR flag is decoded; the counters are cumulative and maintained per channel. xlcan v0.9 checks
this fixed 42-B layout and has no older reply-length variants. Byte [24]
retains the lifecycle state (`4` = OPERATIONAL); the driver uses this echo
for its existing lifecycle check, while byte [3] reports the CAN error state.
The WARNING level (96..127) continues to be derived from TXERR/RXERR.

### op 0x48 — last TX completion trace (optional diagnostic)
- Command: plen = 0 for CH0 or plen = 1 with `[0] = channel` (0/1), like
  op 0x46. An invalid channel receives the usual 1-byte status-2 reject.
- Reply payload: fixed 16 B, 32 B including the reply header. This op is
  RAM-only: it does not read SR/IR/ECC and therefore cannot clear IR or
  disturb error decoding. `valid = 0` means that no CMR completion has been
  captured since reset; all other fields then describe no TX attempt.

```
[0..3] u32 sequence LE   incremented per TX completion snapshot (including timeout)
[4]    u8 sr             SR sampled with the completion snapshot
[5]    u8 ir             IR snapshot (the hardware register was clear-on-read)
[6]    u8 ecc            ECC captured before that IR read
[7]    u8 can_err        0 = ACTIVE/WARNING, 1 = PASSIVE, 2 = BUS-OFF
[8]    u8 tec_before     TXERR immediately before CMR
[9]    u8 tec_after      TXERR in the completion snapshot
[10]   u8 rxerr_after    RXERR in the completion snapshot
[11]   s8 rc             same completion result as op 0x46 last_tx_rc
[12]   u8 polls          number of SR polls in the completion window
[13]   u8 valid          1 = snapshot contains a TX attempt
[14..15] reserved        zero
```

`xlcan_probe.py` queries this op after every accepted periodic TX and in each
DIAG cycle. Thus the first roughly ten TX attempts can be compared directly
by `sequence`, including SR/IR/ECC and the hardware TEC before/after values.
The op is optional for older firmware and is not required by xlcan v0.9.

### op 0x47 — RAM map / op 0x50 — dispatch map
Unused by the current driver. 0x50 replies with header status 3 (reject)
to foreign ops — the basis of the BC_DISPATCH routing.

## 4. Not reachable through this interface (proven)

- **EP0-OUT data stage in running mode:** 6/7, engine limitation
  (six-legs proof 2026-12-21, m53-m58). This is exactly why xlcan
  speaks its own bulk protocol and is NOT a gs_usb fork (gs_usb
  firmware would need EP0-OUT for firmware descriptors and bittiming
  requests).

## 5. Boot-code load path (proven by the loader; driver E2E green since v0.1r)

Sources: fwloader.py (open_device/boot_load), replug evidence
2026-12-22 (v0.1q/r). The boot code runs in config 1, the firmware
serves config 2; the firmware does NOT re-enumerate after start (no
pull-up toggle, descriptors boot code = firmware identical). Hence:
the entire load runs in a CONFIG-2 session, otherwise the firmware is
deaf after start (v0.1n/p evidence).

| Step | Command | Details |
|---|---|---|
| Config switch | usb_driver_set_configuration(udev, 2) | asynchronous, kernel-safe from probe; boot code only |
| Boot-code identity | bulk OUT raw 4 B {0x33,0,0,0} | reply[0]==0xB3, ASCII "bootcode:" from reply[4]; runtime firmware: 0x90-marker protocol |
| Init | 0x41, 60 B zero payload | 60 B reply |
| Chunk | 0x40: {u16 0x40, u16 final, u16 0, u32 ram_addr (0x15000+off), u32 len=1265, data} | ALWAYS pad to 1265 B; non-final ACK 6 B {0xC0,0,0,0} |
| Final | no ACK = auto-start | ACK = start required; the loader always sends start: ctrl bmRequestType 0x40, bRequest 1, wValue 1 (start timeout/-110 after auto-start is NORMAL) |
| Toggle drop | after the firmware re-inits USB, 1 packet per direction can be lost | resend is idempotent; identity gate with retry + drain |

Password-free, RAM-only (flash ops 0x15/0x13 unused). Flash risk: none.

## 6. History (before FW v0.8)

- **op 0x20 ASCII slcan TX (removed in v0.8):** payload was an ASCII line
  of 1..32 bytes without a line ending: `t` + 3 hex ID digits + 1 hex DLC
  + 2*DLC hex data digits for standard frames; `T` used 8 ID digits for
  extended frames; `r`/`R` were the RTR variants without data. Reply
  payload was 1 status byte (`0` = parsed, `2` = reject), sent before the
  deferred CAN transmission. Op 0x23 is its binary successor.
- **TX fallback:** op 0x23 was introduced in FW v0.6 and gained the channel
  byte in v0.7. xlcan v0.5..v0.8 selected it by firmware version and used
  op 0x20 for older firmware. xlcan v0.9 has no ASCII fallback.
- **op 0x22 (configuration through v0.13, reserved since v0.14):** the
  original payload was 8 B; a missing ninth byte defaulted to CH0. The
  channel byte was added in v0.7. Bus-off policy bit 1 was added in v0.3;
  loopback/triple-sampling bits 2/3 in v0.5. FW v0.14 moved this command
  to op 0x25 and reserved op 0x22 for non-host use.
- **op 0x46:** payloads were 26 B in v0.2, 28 B in v0.3 (TXERR/RXERR), and
  42 B from v0.4 (ECC/ALC and error counters). A channel request byte was
  added in v0.7; older hosts used plen = 0 for CH0. xlcan v0.8 and earlier
  used feature and reply-length gates for these variants.
