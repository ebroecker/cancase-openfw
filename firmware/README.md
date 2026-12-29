# firmware/ — openfw, the standard application

Free CAN firmware (RAM-resident) for the CANcase XL: cooperative
superloop, binary bulk command protocol (ops 0x21/0x25/
0x23/0x33/0x46), SJA1000 @ 8 MHz, configurable bus-off recovery
(AUTO or host-controlled NOTIFY).

## Building

Toolchain: arm-none-eabi-gcc 14.2.1 20241119 (Ubuntu package
gcc-arm-none-eabi 15:14.2.rel1-1), target arm7tdmi. The **release
build** is the normal target without every probe flag:

```bash
make clean
make CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
md5sum build/firmware.bin
```

This produces the v0.21 acceptance image **without `EP0_PROBE`, without
`CANCASE_EP0_PROBE`, without ep0_probe.c/op 0x53 and without V4/C3/C5 code**.
Host tests and reproducible builds are software checks; hardware validation
is a separate step:

| Property | Value |
|---|---|
| Size | 37368 B |
| md5 | `a85793d985639ef1bd4e0265b54ea366` |
| Identity (op 0x33) | `openfw cancase-openfw v0.21` |
| ELF | text 37272 / data 96 / bss 925 |
| Release target | normal `make` + `CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST` |

**Important:** `make probe-build` is an older diagnostic variant and is NOT
the v0.21 acceptance image. Always clean before switching flags to avoid
stale objects. Repeated isolated normal builds were byte-identical, and
`arm-none-eabi-nm` confirmed that no EP0-probe symbols are present.

## Compatibility

| Driver | Minimum firmware | CAN TX |
|---|---|---|
| xlcan v0.20 | openfw **v0.20 or newer** | op 0x23 binary only |

**xlcan v0.20 requires FW >= v0.20** because OP 0x21 changed to Peek+ACK;
older firmware is intentionally not compatible. Configuration uses op 0x25; op 0x22
is reserved and must not be sent. Firmware v0.8 removes the ASCII
op-0x20 handler, its parser/formatter, and the associated tests. Op 0x23
keeps the deferred reply discipline: the parse status is returned first,
then `can_send_frame()` runs and reports its real result through op 0x46.
All other ops and the backend file names remain unchanged.

## History

Firmware v0.21 adds the proven CH0/CH1 LED halfword registers
`0x04000112`/`0x04000152` (RX/TX/ERR = bits 0/1/2). RX sets after an accepted
frame, TX only after confirmed completion, and ERR on BEI or transitions into
error-passive/bus-off. A cooperative manager clears after a 75 ms event-
timestamped hold; persistent error sources inhibit ERR clear and idle tasks
perform no LED MMIO. Wire formats, OP handlers, SJA/USB pacing and frame
`ltick` are unchanged. Host tests, ASan/UBSan and repeated identical release
builds pass. The original scoped CH0/Linux python-can hardware acceptance is
complete; see `../docs/v0.21-final-report.md`. CH1, the full kernel staged
validation, Windows, deployment and commit/release steps remain separate.

Firmware v0.20 changes OP 0x21 to Peek+ACK with monotonic request IDs. A
single staging slot re-emits identical records until the matching ACK; the
RX tail moves only on commit. While a stage is open, ring overflow drops new
records instead of overwriting unacknowledged ones. The ring still has 16
slots (15 usable), and all other ops, the CAN engine and USB chunk timing are
unchanged. Hosts retry zero-byte timeouts with a fresh request ID and bounded
backoff; malformed, late or mismatched replies are fail-closed.

Firmware v0.16 bounds the RX drain to at most 8 frames per channel and
superloop pass (16 total across CH0/CH1). This keeps the USB service in the
cooperative loop during sustained CAN floods. Timing, CAN engine, op handlers
and the v0.15 transport flow control are unchanged.

Firmware v0.15 drains an active multi-chunk reply with a bounded service
loop before fetching another command. This prevents silent reply drops and
the resulting host timeout/retry cascade. The drain-gate timing is unchanged
and also follows the final chunk of a multi-chunk reply. Transport addresses,
CAN engine and op handlers are unchanged.

Firmware v0.14 moves configuration from op 0x22 to op 0x25. Op 0x22 is
reserved and must never be sent as a host command.

Firmware v0.3 added the op-0x22 flags bit-1 bus-off policy and TXERR/RXERR
in op-0x46 bytes `[26]`/`[27]`. Firmware v0.4 extended that payload to
42 bytes with ECC/ALC snapshots and error counters. Firmware v0.5 added
loopback and triple-sampling ctrlmode bits. Firmware v0.6 introduced
op-0x23 binary TX; at that time op 0x20 remained as the ASCII alternative.
Firmware v0.7 added dual-channel support and optional channel bytes for
op 0x22/0x23/0x46, with missing bytes defaulting to CH0 for older hosts.
Op 0x21 polls both initialized channels and tags records with their source
channel; its record layout and shared 16-slot ring are unchanged. CH1
engine-init values derived by analogy to CH0 are marked `INTERPRETATION`
in the source. Firmware v0.10 added the op-0x24 counter reset and v0.11
made channel re-initialization teardown-safe. Firmware v0.12 adds bounded
TX-stall self-healing, removes REC from the TX success verdict, disables
EIE in the SJA IER (`0xA3`), and verifies TEC/REC clearing during init with
one bounded RM retry. No protocol or payload layout changed in v0.12.
Firmware v0.13 (developed on branch `feat/fw-v0.12.1`) adds a live
TEC/REC check after engine start with one bounded retry and a distinct
`can_init_rc=-2` failure. Its last-resort stall path permits one final RM
toggle followed by another bounded verify. The identity uses v0.13 because
the existing driver accepts only a strict major.minor version token.
The image above has passed the host tests, ASan/UBSan and two identical
normal release builds; hardware validation remains a separate step.

## Deploying

```bash
# via the library (see ../lib/):
sudo python3 ../lib/examples/load_and_start.py build/firmware.bin
# or as kernel-module firmware (auto-load):
sudo cp build/firmware.bin /lib/firmware/cancase-openfw.bin
```

RAM-only: replugging restores the factory state; no flash writes.

## Layout

```
firmware/
├── Makefile          normal release build (see above); probe-build = old diagnostics
├── include/cancase/  headers (board_hal, candriver, usb_transport, …)
├── linker/           nor_flash.ld (RAM link @ 0x15000)
├── src/              startup.S, main.c, usb_transport.c,
│                     candriver_core.c, candriver_tx.c, candriver_status.c,
│                     led.c, board_hal.c, op_dispatch.c, diag_legacy.c,
│                     ep0_probe.c (old diagnostic variant only, NOT in v0.21 image)
└── test/             unit tests (native)
```

License: MIT (see ../LICENSES/).
