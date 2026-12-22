# xlcan — wire protocol of the openfw firmware v0.7

This document describes the wire protocol implemented by the openfw
sources (`slcan_example.c`, `usb_transport.c`, `main.c`). The USB
transport facts are the proven v0.2 facts (end-to-end chain green
2026-12-19; transport logs 2026-12-20/21). The v0.3/v0.4/v0.5/v0.6/v0.7
op-0x22/op-0x23/op-0x46 extensions are documented from the firmware
source; the host test suite and `probe-build` pass, while hardware
validation is pending.
Everything else belongs in CONCEPT.md under INTERPRETATION/OPEN.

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

**Read strategy (proven):** accumulate reads of <=64 B until `16 + len`
is complete; check the first 4 bytes for the 0x90 marker (desync guard
against garbage); check the op echo against the command sent. Total
reply length <= 512 B.

## 3. Ops

### op 0x33 — identity
- Command: plen = 0.
- Reply payload: ASCII string, e.g. `openfw cancase-openfw v0.7`.
- The boot code (config 1) answers `bootcode: cmd not implemented`
  -> a natural bind gate for the driver.

### op 0x20 — slcan TX (CH0 only)
- Command payload: ASCII slcan line, plen 1..32, NO line ending
  (the firmware parses bounded by plen). Format exactly `slcan_parse_tx`:
  - `t` + 3 hex id + 1 hex DLC + 2*DLC hex data (standard)
  - `T` + 8 hex id + 1 hex DLC + 2*DLC hex data (extended)
  - `r`/`R` variants without data (RTR)
- Reply payload: 1 status byte: `0` = parsed (CAN transmission happens
  AFTER the reply, deferred; result only visible in op 0x46
  `last_tx_rc`), `2` = reject (invalid line). There is no busy status
  in fw v0.2.

### op 0x23 — binary TX (firmware v0.6 and later; channel select in v0.7+)
- Command payload: exactly 16 B; with the existing 8-byte command header
  the complete command is 8 + 16 = 24 B and therefore fits in one 64 B
  USB packet. (The separate reply header is 16 B.) All multi-byte fields
  are little-endian:

```
[0]     u8 ext       0 = standard 11-bit ID, 1 = extended 29-bit ID
[1]     u8 rtr       0 = data frame, 1 = RTR frame
[2]     u8 dlc       0..8; values above 8 are rejected with status 2
[3]     u8 channel   0 = CH0, 1 = CH1 (v0.7+); older drivers send 0
                     (the byte was reserved in v0.6); values above 1 reject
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

- Reply payload: 1 status byte at reply offset 16, exactly as for op
  0x20: `0` = parsed/accepted, `2` = reject. The reply is sent before
  `can_send_frame()`; the real transmission result is reported through
  op 0x46 `last_tx_rc`.
- op 0x20 remains unchanged, fully functional, and CH0-only. Hosts may mix
  ASCII op 0x20 (CH0) and binary op 0x23 (either channel); xlcan v0.5 selects
  op 0x23 automatically only for firmware v0.6 or newer and uses op 0x20 for
  older firmware. xlcan v0.7 sets the op-0x23 channel byte for both netdevs.

### op 0x21 — RX poll
- Command: plen = 0.
- Reply payload: `u8 n` (0..16), then n records of 20 B each:

```
Offset  0: u32 ltick   LE (firmware timestamp, 1 ms tick — unused in v0.1)
Offset  4: u8  ch      (CAN_CH0 = 0, CAN_CH1 = 1 with firmware v0.7+)
Offset  5: u8  ext     (1 = 29-bit id)
Offset  6: u8  rtr     (1 = RTR)
Offset  7: u8  dlc     (0..8)
Offset  8: u32 id      LE (11/29 bit)
Offset 12: u8  data[8] (with dlc < 8 the rest is undefined/0)
```

- Firmware ring: 16 slots shared by both channels, overwrites the oldest on
  overflow. With firmware v0.7+ the firmware polls both initialized channels
  and tags every record with its source channel; uninitialized channels are
  not polled. The record layout itself is unchanged.

### op 0x22 — configuration
- Command payload (8 B, or 9 B with firmware v0.7+):

```
[0..3] u32 bitrate LE  (0 selects the 500000 bit/s default)
[4..7] u32 flags LE
[8]    u8 channel      (v0.7+ only: 0 = CH0, 1 = CH1)
```

  Flag bit 0 = listen-only; bit 1 = bus-off policy in firmware v0.3:
  `1` = AUTO (firmware default), `0` = NOTIFY (host-controlled recovery
  via `restart-ms`/`restart`). Firmware v0.2 ignores bit 1 and remains in
  AUTO policy. In firmware v0.5, bit 2 = loopback (MOD.STM plus CMR.SRR)
  and bit 3 = triple-sampling (BTR1.SAM, only at bitrates up to 500 kbit/s).
  The original 8-byte layout and bits 0/1 are unchanged.
- With an 8-byte payload, or any payload shorter than 9 B, the channel
  defaults to CH0, so older hosts remain compatible. With firmware v0.7+,
  only the selected channel is re-initialized (SJA1000 8 MHz, BTR0/BTR1
  derivation, acceptance mask 0xFFFFFFFF, and the selected bus-off policy).
  Re-initializing CH0 preserves the direction/warm-value registers of an
  active CH1; the original CH0-only sequence is unchanged when CH1 is off.
  A channel value above 1 is rejected without re-initializing either channel.
  xlcan v0.7 requests NOTIFY by clearing bit 1 for both channels.
- Reply payload: 1 result byte: `0` = ok, `1` = can_init_channel failed,
  `2` = invalid channel (header status stays 0).

### op 0x46 — diagnostics
- Command: plen = 0 for CH0 (all older hosts), or plen = 1 with payload
  `[0] = channel` (0 = CH0, 1 = CH1) for firmware v0.7+. A channel value
  above 1 receives a 1-byte status-2 reject reply.
- Reply payload: 42 B for firmware v0.4 and later, 28 B for v0.3, or
  26 B for v0.2; offsets are relative to the payload start. With firmware
  v0.7+, channel-dependent values come from the selected channel:

```
[0]  hal_rc          [1]  restore_err     [2]  can_init_rc (selected channel)
[3]  state           (selected channel; end-to-end evidence: 4 = running chain;
                      enum in candriver.h, outside the driver)
[4]  u32 tx_count    [8]  u32 rx_count    [12] u32 busoff_count (selected channel)
[16] u8 ring h       [17] u8 ring t      [18] u8 ring used (shared RX ring)
[19] s32 last_tx_rc  (result of the LAST can_send_frame on the selected channel)
[23] u8 hal raw      [24] u8 state echo  [25] u8 selftest flag
[26] u8 txerr        [27] u8 rxerr       (SJA1000, v0.3+)
[28] u8 last_ecc     [29] u8 last_alc    (error snapshots, v0.4+)
[30..33] u32 bus_error_count LE          (v0.4+)
[34..37] u32 arb_lost_count LE           (v0.4+)
[38..41] u32 overrun_count LE            (v0.4+)
```

For v0.4 and later the payload length is 42 B, so the complete reply is
58 B and fits in one 64 B USB chunk.
The ECC/ALC values are snapshots taken when an error IR flag is
decoded; the counters are cumulative and, with firmware v0.7+, are maintained
per channel. Hosts must length-gate each extension so that 26-byte v0.2 and
28-byte v0.3 replies remain readable. The 42-byte layout itself is unchanged
by channel selection.

### op 0x47 — RAM map / op 0x50 — dispatch map
Unused by the driver v0.1. 0x50 replies with header status 3 (reject)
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
