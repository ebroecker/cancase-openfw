# cancase-openfw

Open firmware and host software for the **CANcase XL**, USB **VID `0x1248` /
PID `0x1001`**. The repository contains an independent firmware
implementation, a python-can backend, a firmware loader and the Linux
SocketCAN module `xlcan`.

## Status

The current pinned firmware is **openfw v0.21**:

```text
Image:  kernel/xlcan/fw/cancase-openfw.bin
Size:   37368 bytes
MD5:    a85793d985639ef1bd4e0265b54ea366
SHA256: dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63
```

Verify the tracked image:

```bash
sha256sum -c kernel/xlcan/fw/cancase-openfw.bin.sha256
md5sum kernel/xlcan/fw/cancase-openfw.bin
```

### What works

- **Linux and Windows 11 with python-can:** RAM load and classical CAN RX/TX
  through the `cancase` backend.
- **Linux SocketCAN:** CAN RX/TX through the `xlcan` kernel module.
- **RX/TX/ERR LEDs:** visual channel status on supported hardware.
- **RAM load:** proven boot-code loading; power-cycling restores boot code.
- **Peek+ACK protocol:** safe RX retries with request IDs and
  acknowledgement-based commit.

Windows 11 is proven with v0.21 (two consecutive 2000-frame soak runs via the
python-can backend). CH1 and the full xlcan staged run remain untested.

### Known limits

- The documented loaders are **RAM-only**. Power-cycling restores boot code.
  A separate flash path has been proven historically, but it is outside
  these instructions; no flash command is provided here.
- Shutdown/`ip link down` is a **host stop only**. The controller may remain
  on-bus; use a power cycle before a fresh firmware session.
- OP23 TX success means parse acceptance, not a CAN-bus acknowledgement.
  Check OP46 diagnostics for the recorded result.
- Classical CAN only in the python-can backend: no CAN FD, custom timing,
  listen-only mode or `receive_own_messages=True`.
- The RX ring has 16 slots (15 usable). Sustained overload can still lose
  records; Peek+ACK protects staged records but does not enlarge the ring.

## Documentation

- [Firmware architecture and dependency rules](docs/firmware-architecture.md)
- [python-can on Linux and Windows](docs/usage-python-can.md)
- [Linux kernel module xlcan](docs/usage-xlcan.md)
- [Reproducible firmware build](docs/firmware-build.md)
- [Wire protocol](docs/PROTOCOL.md)
- [Interoperability and legal context](docs/INTEROP.md)

## Offline tests

From the repository root:

```bash
python3 -m unittest discover -s tests -t .
make -C firmware test
make -C kernel/xlcan W=1
```

The Python baseline is **126/126**: 50 production, 67 offline hardware-runner
and 9 diagnostic/kernel-contract tests. Hardware-runner tests use mocks and do
not access devices.

## Unofficial project and liability

This is an **unofficial, independent community project**. It is **not a
Vector product**, is not affiliated with or endorsed by Vector Informatik,
and does not include Vector firmware or documentation. CANcase XL and
Vector are trademarks of their respective owner.

Use the software at your own risk. Incorrect USB configuration, firmware,
bitrate, wiring or termination can disrupt a CAN bus or damage equipment.
Verify a known-safe setup and keep a recovery path. The authors provide no
warranty and accept no liability for damage, bus disruption or data loss.
See `docs/INTEROP.md` for the project's interoperability context; this is
not legal advice.

## Project origin

Completely created with AI — no manual line of source code so far.
The AI generated all firmware, driver and host sources; 
human contributions were requirements, review decisions and
hardware acceptance runs.

## License and repository

MIT for `lib/` and `firmware/`; GPL-2.0 for `kernel/xlcan/` (see
`LICENSES/`).

<https://github.com/ebroecker/cancase-openfw>
