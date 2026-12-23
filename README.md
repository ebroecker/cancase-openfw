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

### 2. firmware/ — openfw, the standard application

A free CAN firmware based on the SJA1000 (binary bulk backend), built with
arm-none-eabi-gcc. It implements a binary bulk command protocol
(ops 0x21/0x25/0x23/0x33/0x46) and runs RAM-resident — details:
`docs/PROTOCOL.md`.

```bash
cd firmware && make probe-build   # build/firmware.bin
```

### 3. kernel/xlcan — SocketCAN driver

Linux kernel module that uses openfw **v0.14 or newer** and provides `can0`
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
