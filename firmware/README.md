# firmware/ — openfw, the standard application

Free CAN firmware (RAM-resident) for the CANcase XL: cooperative
superloop, slcan-style bulk command protocol (ops 0x20/0x21/0x22/
0x33/0x46), SJA1000 @ 8 MHz, automatic bus-off recovery.

## Building

Toolchain: arm-none-eabi-gcc 14.2.1 20241119 (Ubuntu package
gcc-arm-none-eabi 15:14.2.rel1-1), target arm7tdmi. The **release
build** is a single target:

```bash
make probe-build     # = clean + EP0_PROBE=1 CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
md5sum build/firmware.bin
```

This produces the proven release image (end-to-end tested against the
kernel driver):

| Property | Value |
|---|---|
| Size | 51156 B |
| md5 | `75db2d746e6c13990d764153420ef706` |
| Identity (op 0x33) | `openfw cancase-openfw v0.2` |
| ELF | text 51080 / data 76 / bss 744 |
| Reproducible | yes — a clean build produced the identical md5 (2026-12-22) |

**Important:** plain `make` (without `probe-build`) builds a smaller
default variant WITHOUT ep0_probe/op-0x53 diagnostics and with the
selftest identity branch — that is NOT the tested release image.
The stale-object trap is documented in a Makefile comment
(`probe-build` forces a clean build for exactly that reason).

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
