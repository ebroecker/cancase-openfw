# firmware/ — openfw, the standard application

Free CAN firmware (RAM-resident) for the CANcase XL: cooperative
superloop, slcan-style bulk command protocol (ops 0x20/0x21/0x22/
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
| Size | 55164 B |
| md5 | `490c73b4fbc1d824a3968d3b2cd61923` |
| Identity (op 0x33) | `openfw cancase-openfw v0.7` |
| ELF | text 55080 / data 84 / bss 812 |
| Release target | `probe-build` (clean + EP0_PROBE=1 + -DCANCASE_NO_SELFTEST) |

**Important:** plain `make` (without `probe-build`) builds a smaller
default variant WITHOUT ep0_probe/op-0x53 diagnostics and with the
selftest identity branch — that is NOT the tested release image.
The stale-object trap is documented in a Makefile comment
(`probe-build` forces a clean build for exactly that reason).

Firmware v0.3 added the op-0x22 flags bit-1 bus-off policy
(`1` = AUTO, `0` = NOTIFY/host-controlled) and TXERR/RXERR in op-0x46
bytes `[26]`/`[27]`. Firmware v0.4 extends that payload to 42 bytes:
`[28]`/`[29]` contain the last ECC/ALC error snapshots, followed by
little-endian bus-error, arbitration-lost, and overrun counters at
`[30..33]`, `[34..37]`, and `[38..41]`. The complete 58-byte reply
fits in one USB chunk. Firmware v0.5 adds op-0x22 flags bit 2 for
loopback (MOD.STM plus CMR.SRR for transmission, with returned frames
available through op 0x21) and bit 3 for triple-sampling (BTR1.SAM,
only at bitrates up to 500 kbit/s). The existing command layout and
bits 0/1 are unchanged. Firmware v0.6 adds op 0x23 binary TX with a
fixed 16-byte payload (`ext`, `rtr`, `dlc`, channel/reserved, little-endian
ID, and eight data bytes). It uses the same deferred reply/status discipline
as op 0x20; the ASCII op 0x20 remains fully functional and both ops may
be mixed. Firmware v0.7 adds dual-channel support: op 0x22 accepts an
optional ninth payload byte, op 0x23 uses byte 3, and op 0x46 accepts an
optional one-byte channel payload (0 = CH0, 1 = CH1). Missing channel bytes
retain the CH0 behavior of older hosts. Op 0x21 polls both initialized
channels and tags records with their source channel; its record layout and
shared 16-slot ring are unchanged. Op 0x20 remains CH0-only. CH1 engine-init
values derived by analogy to CH0 are marked `INTERPRETATION` in the source.
The image above has passed the host tests and `probe-build`; hardware
validation, especially for CH1, is intentionally not part of this
software-only update.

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
