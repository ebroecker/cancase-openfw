# Linux kernel module `xlcan`

## Compatibility and scope

`xlcan` exposes openfw channels as SocketCAN interfaces `can0` and `can1`.
**xlcan 0.20 requires openfw v0.20 or newer** because OP21 uses the Peek+ACK
request-ID protocol. This release pins openfw v0.21. Older pumps/images are
incompatible; compatibility with unspecified future versions is not claimed.

The kernel runtime path uses **USB Config 2**. This is separate from the
Config-1 userspace python-can backend. Config-2 loader/binding evidence is
from the historical v0.20 B1 run; the scoped v0.21 hardware acceptance was
Config-1 Linux CH0 python-can and is not a v0.21 SocketCAN release
validation.

Pinned firmware:

```text
kernel/xlcan/fw/cancase-openfw.bin
Size:  37368 bytes
MD5:   a85793d985639ef1bd4e0265b54ea366
SHA256: dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63
```

Verify it from the repository root:

```bash
sha256sum -c kernel/xlcan/fw/cancase-openfw.bin.sha256
md5sum kernel/xlcan/fw/cancase-openfw.bin
```

## Common prerequisites

- A supported Linux kernel and its matching headers
- `build-essential`, `kmod`, `can-utils` and PyUSB for the manual loader
- The pinned firmware image above
- A correctly terminated CAN bus and a known partner/oracle for TX tests

Debian/Ubuntu package installation:

```bash
sudo apt update
sudo apt install build-essential kmod can-utils linux-headers-$(uname -r) python3-usb
```

The header package must match the running kernel. A module built for one
kernel cannot simply be loaded into another.

## Option A — DKMS

DKMS rebuilds the module when a new kernel is installed. `dkms.conf` sets
`PACKAGE_VERSION="0.20"`, `DEST_MODULE_LOCATION[0]="/updates/dkms"` and
`AUTOINSTALL="yes"`.

Use a fresh source directory and a clean release checkout; back up any
existing `/usr/src/xlcan-0.20` first. `git archive HEAD kernel/xlcan` copies
tracked files only, excluding untracked local MOK keys and build products.
Before extraction, inspect `git ls-files kernel/xlcan` and verify that it
contains no private signing material; do not proceed if it does. From the
repository root:

```bash
git ls-files kernel/xlcan
sudo apt install dkms linux-headers-$(uname -r)
sudo install -d /usr/src/xlcan-0.20
git archive HEAD kernel/xlcan | sudo tar -x -C /usr/src/xlcan-0.20 --strip-components=2
sudo install -D -m 0644 kernel/xlcan/fw/cancase-openfw.bin /lib/firmware/cancase-openfw.bin
sudo dkms add -m xlcan -v 0.20
sudo dkms build -m xlcan -v 0.20
sudo dkms install -m xlcan -v 0.20
sudo modprobe can
sudo modprobe xlcan
```

On kernel upgrades, DKMS autoinstall builds xlcan for the new kernel when
headers and signing requirements are satisfied. Check with:

```bash
dkms status -m xlcan -v 0.20
uname -r
```

For an xlcan version upgrade, use a new `PACKAGE_VERSION` and matching
source directory, then migrate deliberately; do not overwrite a working
module before the replacement has built successfully. Firmware updates are
independent of DKMS: install the new pinned BIN in `/lib/firmware` and
power-cycle the device.

Secure Boot still requires an enrolled, trusted signing key. See
`kernel/xlcan/sign-module.sh` and `kernel/xlcan/README.md`; never commit
private keys.

**Phase-D verification:** DKMS 3.2.2 has no `--dry-run` action. `add`,
`build` and `install` were therefore exercised with disposable
`--dkmstree`, `--sourcetree` and `--installtree` paths. The install action
used `fakeroot` only to satisfy its UID check and `--no-depmod`; no module
was installed into `/lib/modules`, no productive DKMS entry was changed,
and no module was loaded. Compilation passed; the automatic signing step
reported permission denied for the productive MOK path and was not bypassed.
See `phase-d-verification.md`.

## Option B — without DKMS

### 1. Build for the running kernel

```bash
make -C kernel/xlcan KDIR=/lib/modules/$(uname -r)/build clean
make -C kernel/xlcan KDIR=/lib/modules/$(uname -r)/build W=1
```

### 2. Load openfw with `fwloader` (Config-2/B1 path)

Stop any userspace CAN session and power-cycle into boot code. The
standalone loader may remove/detach `xlcan` and switches the boot device to
Config 2 before download:

```bash
sudo modprobe -r xlcan
sudo python3 lib/python/fwloader.py kernel/xlcan/fw/cancase-openfw.bin
```

This is the proven B1/Config-2 loader path. Do not use it in an active
Config-1 python-can session. The download is RAM-only; power-cycling returns
to boot code.

Alternatively, the kernel can perform the load itself when the pinned image
is installed and `fw_load=1` (the default):

```bash
sudo install -D -m 0644 kernel/xlcan/fw/cancase-openfw.bin /lib/firmware/cancase-openfw.bin
```

In that automatic path the driver detects Config-1 boot code, requests
Config 2, loads through `request_firmware()` and binds after the identity
check. The kernel loader does **not** verify the release MD5 itself; perform
the SHA-256/MD5 check shown above before installing the image. Do not call
`set_configuration` manually on running firmware.

### 3. Install and load the module

```bash
sudo install -D -m 0644 kernel/xlcan/xlcan.ko /lib/modules/$(uname -r)/extra/xlcan.ko
sudo depmod -a
sudo modprobe can
sudo modprobe xlcan
```

For a non-persistent test, `sudo insmod kernel/xlcan/xlcan.ko` can replace
the `install`/`depmod` steps. Unload with `sudo modprobe -r xlcan`.

### 4. Configure SocketCAN

```bash
sudo ip link set can0 type can bitrate 500000
sudo ip link set can0 up
ip -details -statistics link show can0
candump can0
# In another terminal, only with a known partner/oracle:
cansend can0 123#DEADBEEF
```

Shutdown is a host/interface stop, not a firmware reset. The controller can
remain on-bus; power-cycle before a fresh firmware session.

## udev permissions and stability

Kernel module loading normally requires root, so a USB user rule is mainly
needed for `fwloader` and userspace probes. An example for `plugdev` is:

```udev
SUBSYSTEM=="usb", ATTR{idVendor}=="1248", ATTR{idProduct}=="1001", GROUP="plugdev", MODE="0660", ENV{ID_MM_DEVICE_IGNORE}="1"
```

Install as `/etc/udev/rules.d/60-cancase-openfw.rules`, then:

```bash
sudo usermod -a -G plugdev "$USER"
sudo udevadm control --reload-rules
# Log out/in after group changes and replug the device.
```

Do not add a `RUN+="modprobe ..."` rule: automatic probing/loading can race
`fwloader`, ModemManager and a power cycle. The rule above was
syntax-checked with `udevadm verify`, not hardware-tested in Phase D.

## Dry-run and troubleshooting

Safe checks that do not load or install anything:

```bash
make -C kernel/xlcan -n KDIR=/lib/modules/$(uname -r)/build W=1
modprobe --dry-run --verbose can
modprobe --dry-run --verbose xlcan
dkms status
sudo dmesg | tail -n 80
```

If binding fails, verify the BIN hash, running-kernel headers, firmware
identity `openfw cancase-openfw v0.21`, Config-2 runtime state and kernel
log. A Config-1 userspace session and an `xlcan` session must never own the
device simultaneously.
