# firmware/ — openfw, the standard application

Free CAN firmware (RAM-resident) for the CANcase XL: cooperative
superloop, binary bulk command protocol (ops 0x21/0x22/
0x23/0x33/0x46), SJA1000 @ 8 MHz, configurable bus-off recovery
(AUTO or host-controlled NOTIFY).

## Building

Toolchain: arm-none-eabi-gcc 14.2.1 20241119 (Ubuntu package
gcc-arm-none-eabi 15:14.2.rel1-1), target arm7tdmi. The **release
build** is a single target:

```bash
make probe-build     # = clean + EP0_PROBE=1 CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
md5sum build/firmware.bin
```

This produces the release image. Host tests and `probe-build` are
software checks; hardware validation is a separate step:

| Property | Value |
|---|---|
| Size | 59288 B |
| md5 | `cd241b6dd1efe9acd1765a8c8ace821c` |
| Identity (op 0x33) | `openfw cancase-openfw v0.13` |
| ELF | text 59204 / data 84 / bss 844 |
| Release target | `probe-build` (clean + EP0_PROBE=1 + -DCANCASE_NO_SELFTEST) |

**Important:** plain `make` (without `probe-build`) builds a smaller
default variant WITHOUT ep0_probe/op-0x53 diagnostics and with the
selftest identity branch — that is NOT the tested release image.
The stale-object trap is documented in a Makefile comment
(`probe-build` forces a clean build for exactly that reason).

## Compatibility

| Driver | Minimum firmware | CAN TX |
|---|---|---|
| xlcan v0.9/v0.10 | openfw **v0.8 or newer** | op 0x23 binary only |

**xlcan v0.9 and v0.10 require FW >= v0.8.** Firmware v0.8 removes the ASCII
op-0x20 handler, its parser/formatter, and the associated tests. Op 0x23
keeps the deferred reply discipline: the parse status is returned first,
then `can_send_frame()` runs and reports its real result through op 0x46.
All other ops and the backend file names remain unchanged.

## History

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
The image above has passed the host tests, ASan/UBSan and `probe-build`;
hardware validation of the post-start check and final RM toggle remains a
separate step.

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
├── Makefile          probe-build = release (see above)
├── include/cancase/  headers (board_hal, candriver, usb_transport, …)
├── linker/           nor_flash.ld (RAM link @ 0x15000)
├── src/              startup.S, main.c, usb_transport.c, candriver.c,
│                     board_hal.c, slcan_example.c, diag_legacy.c,
│                     ep0_probe.c (op-0x53 diagnostics, release build only)
└── test/             unit tests (native)
```

License: MIT (see ../LICENSES/).
