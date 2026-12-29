# cancase-openfw

An open-source software stack for the **CANcase XL** (Vector Informatik,
USB VID 0x1248/PID 0x1001): a host library, a free standard firmware,
and a Linux kernel module. The CANcase XL is a well-established CAN
measurement device; there is no vendor Linux support for it. This
project closes that gap with independently developed, freely licensed
software.

```
cancase-openfw/
├── lib/       host library (Python): fwloader + examples
├── firmware/  openfw — free standard firmware (RAM-resident)
├── kernel/    xlcan — SocketCAN kernel module (netdevs can0/can1)
└── docs/      protocol and architecture documentation
```

## Components

### 1. lib/ — your own software on the CANcase XL

`lib/python/fwloader.py` is the host library: it talks to the device's
boot code and loads arbitrary firmware images into RAM (password-free,
RAM-only, no flash writes — replug always restores the factory state).
Examples:

```bash
sudo pip3 install pyusb          # only dependency
cd lib/examples
sudo python3 identify.py                       # who is running in the device?
sudo python3 load_and_start.py                 # load + start openfw
sudo python3 ../python/fwloader.py my_image.bin   # any image
```

### 2. python-can backend `cancase`

`lib/python/cancase_interface.py` provides a direct python-can `BusABC`
backend using the openfw v0.21 config-1 loader and Peek+ACK transport. It
requires **python-can** and **PyUSB/libusb**; no kernel driver is used.
Linux uses usbdevfs through libusb. On Windows, install PyUSB with its
libusb-1.0 backend and bind the CANcase XL to **WinUSB with Zadig**. The
Windows path uses the same adapter; **v0.21 has not been hardware-tested on
Windows**. Earlier v0.19b evidence does not validate this image.

```bash
python3 -m pip install python-can pyusb
export PYTHONPATH="$PWD/lib/python${PYTHONPATH:+:$PYTHONPATH}"
```

```python
import can
import cancase_interface  # registers interface="cancase"

with can.Bus(interface="cancase", channel=0, bitrate=500000,
             image="/absolute/path/to/cancase-openfw.bin",
             ignore_config=True) as bus:
    msg = bus.recv(timeout=1.0)  # None on timeout
    if msg is not None:
        print(msg)

    bus.send(can.Message(
        arbitration_id=0x123, data=b"\xDE\xAD\xBE\xEF", dlc=4,
        is_extended_id=False))
```

If `image` is omitted, the pinned image at
`kernel/xlcan/fw/cancase-openfw.bin` is used. Its MD5 must equal
`a85793d985639ef1bd4e0265b54ea366`; other images are rejected. Start with a
fresh power cycle in boot config 1. An active kernel driver is an error:
unload `xlcan` first. The backend never calls `set_configuration()` and never
detaches a driver.

Limits and semantics:

- Classic CAN 2.0 only; CAN FD, custom timing, listen-only and
  `receive_own_messages=True` are unsupported. Filters are software filters.
- `recv(timeout)` uses idle OP21 polling. Exhausted `got=0` retries are
  idempotent, quarantined and counted separately from transport errors.
- OP23 `send()` confirms **parse acceptance**, not a CAN bus acknowledgement.
  Actual TX result is available through OP46 diagnostics.
- Normal `shutdown()` drains OP21 through confirmed `n=0`, then reads OP46
  and finishes with OP33 ident. Unread messages remain available in
  `bus.late_messages`; transport failures close in quarantine instead.
- Shutdown is a **host stop only**. The controller stays on-bus until the
  CANcase is power-cycled. Use a new bus instance after a fresh power cycle.

### 3. firmware/ — openfw, the standard application

A free CAN firmware based on the SJA1000 (binary bulk backend), built with
arm-none-eabi-gcc. It implements a binary bulk command protocol
(ops 0x21/0x25/0x23/0x33/0x46) and runs RAM-resident — details:
`docs/PROTOCOL.md`. Firmware v0.21 adds the proven CH0/CH1 RX/TX/ERR LEDs
with a 75 ms cooperative clear hold; wire protocol and USB/CAN pacing are
unchanged. The scoped CH0/Linux python-can acceptance and its limits are
documented in `docs/v0.21-final-report.md`.

```bash
cd firmware
make clean
make CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST   # normal v0.21 image, NO probe flags
md5sum build/firmware.bin
```

Do not use `probe-build` or `build-probe-ALT-nicht-flashen/` for v0.21
acceptance; those are old diagnostic artifacts.

### 4. kernel/xlcan — SocketCAN driver

Linux kernel module that uses openfw **v0.20 or newer** and provides `can0`
and `can1` as regular SocketCAN interfaces. It automatically loads the firmware
from `/lib/firmware/cancase-openfw.bin` when the device is plugged in.
Manual: `kernel/xlcan/README.md`.

```bash
cd kernel/xlcan && make && sudo insmod xlcan.ko
sudo ip link set can0 type can bitrate 500000 && sudo ip link set can0 up
candump can0
```

## Documentation

- `docs/PROTOCOL.md` — USB/command protocol (proven facts)
- `docs/ARCHITECTURE.md` — stack design
- `docs/INTEROP.md` — interoperability and legal context

## License

MIT for `lib/` and `firmware/`, GPL-2.0 for `kernel/xlcan/`
(see `LICENSES/`).

## Trademarks

CANcase XL is a product of Vector Informatik GmbH. "CANcase XL",
"Vector" and any Vector product names are trademarks or registered
trademarks of Vector Informatik GmbH. This project is an independent,
community effort, not affiliated with, endorsed by or supported by
Vector Informatik GmbH. The trademark names are used solely to refer
to the hardware this software works with (nominative use).

## Repository

<https://github.com/ebroecker/cancase-openfw>

```
git clone https://github.com/ebroecker/cancase-openfw.git
```
