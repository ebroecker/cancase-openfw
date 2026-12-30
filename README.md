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

- **Config-1 userspace:** RAM load, runtime identity, CAN start, RX/TX and
  host-side shutdown through the python-can `cancase` backend.
- **Config-2 kernel path (historical v0.20 B1 evidence):** boot-code
  detection, firmware load and xlcan binding; SocketCAN uses OP25 for CAN
  start. A complete v0.21 staged/two-channel SocketCAN run has not been
  performed.
- **CAN RX/TX:** classical CAN 2.0, with scoped Linux CH0 D3/D4 and
  2000-frame v0.21 acceptance evidence.
- **RX/TX/ERR LEDs:** CH0/CH1 firmware support with cooperative hold/clear;
  visual and counter evidence is scoped, not a complete error-matrix proof.
- **Peek+ACK:** OP21 request IDs, non-consuming peek, idempotent retry and
  commit only after a matching ACK. xlcan 0.20 requires openfw v0.20 or
  newer; this release pins v0.21. Older pumps/images are incompatible, and
  compatibility with unspecified future versions is not claimed.

Windows 11 Config-1 load/runtime was proven with the earlier v0.19b image.
**v0.21 has not been hardware-tested on Windows**, CH1 lacks complete
acceptance, and the full xlcan staged run is not a v0.21 release proof.

### Known limits

- The documented loaders are **RAM-only**. Power-cycling restores boot code.
  A separate flash path has been proven historically, but it is outside
  these instructions; no flash command is provided here.
- Shutdown/`ip link down` is a **host stop only**. The controller may remain
  on-bus; use a power cycle before a fresh firmware session.
- Never call `set_configuration` after firmware start in a Config-1
  userspace session. Config-1 python-can and Config-2 xlcan are distinct
  paths and must not own the device simultaneously.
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
- [Phase-D command verification and platform limits](docs/phase-d-verification.md)
- [Wire protocol](docs/PROTOCOL.md)
- [Interoperability and legal context](docs/INTEROP.md)

## Offline tests

From the repository root:

```bash
python3 -m unittest discover -s tests -t .
make -C firmware test
make -C kernel/xlcan W=1
```

The Phase-C Python baseline is **126/126**: 50 production, 67 offline
hardware-runner and 9 diagnostic/kernel-contract tests. Hardware-runner
tests use mocks and do not access devices. See
`docs/v0.21-phase-c-report.md` for that separate gate.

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

## License and repository

MIT for `lib/` and `firmware/`; GPL-2.0 for `kernel/xlcan/` (see
`LICENSES/`).

<https://github.com/ebroecker/cancase-openfw>
