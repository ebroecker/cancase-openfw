# xlcan — SocketCAN driver for the CANcase XL (openfw)

Linux kernel module: turns a CANcase XL running the openfw firmware
into regular SocketCAN interfaces (`can0` and `can1`). `candump`, `cansend`,
`ip -details link show` — all standard tooling.

**Basis:** firmware v0.21 (openfw) with xlcan v0.20; the driver speaks
the proven bulk command protocol (see docs/PROTOCOL.md) and requires
firmware >= 0.20 for OP 0x21 Peek+ACK. Not a gs_usb fork: EP0-OUT data stages
are proven impossible in the running mode of the USB engine (m53-m58)
— see docs/CONCEPT.md. Firmware v0.21 adds the proven CH0/CH1 RX/TX/ERR
LEDs with a 75 ms cooperative clear hold; the wire protocol is unchanged.

**Config op:** FW v0.21 and xlcan v0.20 use op 0x25. Op 0x22 is reserved
and must never be sent as a host command.

## Prerequisites

- A CANcase XL; the firmware is loaded automatically by the driver
  (since v0.1n, see "Firmware loading"): copy `fw/cancase-openfw.bin`
  to `/lib/firmware/` once; afterwards replug = working `can0` and `can1`,
  zero manual steps.
- Kernel headers: `sudo apt install linux-headers-$(uname -r)`
- can-utils: `sudo apt install can-utils`
- python3 + pyusb (only for step D0): `sudo apt install python3-usb`

### The counterpart: oracle stick via `test/hardware/xlcan_oracle.py`

The oracle stick is driven ONLY raw via pyserial (proven end-to-end
practice: python-can's slcan init does not open the stick reliably;
therefore a validated C/S6/O/F preflight with max. 2 cycles, the
S6-BEL first-access quirk is factored in). The script acts as the
counterpart for all DUT tests:

```
# DUT reception: 10 frames on 0x7A1 (seq 00..09, 0xA5 payload) —
# DUT side: xlcan_probe.py --monitor or candump must see them
sudo python3 test/hardware/xlcan_oracle.py --send 10

# verify DUT transmission (D4/D0 --tx): listen and give a verdict —
# GREEN on exactly 1 hit and 0 background frames
sudo python3 test/hardware/xlcan_oracle.py --expect 't1234DEADBEEF'

# continuous dialogue: every received frame comes back with id+0x100, seq+1
sudo python3 test/hardware/xlcan_oracle.py --listen 30 --echo

# combined: send first, then listen in the same run
sudo python3 test/hardware/xlcan_oracle.py --send 100 --listen 5
```

Options: `--port /dev/ttyUSB0`, `--scode S6` (bitrate code, S6 = 500k,
table at the top of the script; the DUT side must use the same
bitrate), `--interval` (send spacing), `--listen SECONDS`,
`--echo-offset`. The stick stays in the O position after the run
(proven practice).

## Firmware loading (automatic since v0.1n)

Firmware v0.21 runs RAM-resident: every replug discards it —
afterwards the **boot code** runs (USB config 1). Since v0.1n the
driver reloads it by itself: the probe detects config 1, fetches the
image via `request_firmware()` from `/lib/firmware/cancase-openfw.bin`,
transfers it over the proven boot-code RAM path (op 0x40,
password-free, zero flash risk) and starts it. The device serves
USB config 2, xlcan binds automatically and can0/can1 appear.
**Replug = no manual step anymore.**

One-time setup:

```
sudo cp fw/cancase-openfw.bin /lib/firmware/
#   (image: openfw cancase-openfw v0.21, 37368 B,
#    md5 a85793d985639ef1bd4e0265b54ea366)
```

What a replug looks like (fully automatic, watch only):

```
sudo dmesg -w
#  xlcan 1-2:1.0: Boot code in config 1: switch to config 2
#              requested, firmware load follows
#  xlcan 1-2:2.0: Boot code in config 2: loading openfw
#  xlcan 1-2:2.0: openfw (37368 B) loaded to RAM and started -
#              identity bind follows
#  xlcan 1-2:2.0: FW v0.21, 2 Kanaele, bin-TX
#  xlcan 1-2:2.0 can0: CANcase XL netdev ch0 (FW ident: openfw ...)
#  xlcan 1-2:2.0 can1: CANcase XL netdev ch1 (FW ident: openfw ...)
sudo ip link set can0 type can bitrate 500000 && sudo ip link set can0 up
```

The load runs entirely in a config-2 session (equivalent to the
host-side loader, proven in v0.1r): the started firmware serves the
config-2 endpoints without re-enumeration; binding happens in the
same probe.

Can be disabled: `modprobe xlcan fw_load=0` (then the old manual path
via the fwloader applies, see the cancase-openfw repository). If the
file is missing from /lib/firmware/, the driver logs a clear hint and
does not bind (fail-closed, no flying blind). The old rule
"replug = reflash" still holds for the RAM state — only the manual
step is gone.

## Building and loading

```
cd xlcan
make                      # xlcan.ko
sudo modprobe can         # if not loaded yet
sudo insmod xlcan.ko
dmesg | tail              # "CANcase XL netdev (FW ident: openfw ...)"
ip link show              # can0 is there
```

Unloading: `sudo rmmod xlcan`.

### Secure Boot: "Key was rejected by service" (the usual Ubuntu case)

With Secure Boot active (check: `mokutil --sb-state`), the kernel
loads signed modules only. One-time setup (standard Ubuntu way,
script-supported):

Shortcut WITHOUT reboot: Ubuntu already maintains an enrolled MOK
(`/var/lib/shim-signed/mok/` — the VirtualBox modules load with it,
for example). `./sign-module.sh use-ubuntu` links exactly that key
here; then `sudo make && sudo insmod xlcan.ko` — no enrollment reboot
needed. The own-MOK path (below) remains the clean long-term
solution but needs the one-time reboot enrollment.

```
./sign-module.sh init        # create MOK.priv/MOK.der
./sign-module.sh enroll      # = sudo mokutil --import MOK.der
                              # choose a password, REBOOT, in the blue
                              # MOK menu: Enroll MOK -> Continue -> password
make                          # the Makefile now signs xlcan.ko automatically
sudo insmod xlcan.ko
```

Alternative (faster, but global): disable Secure Boot in the BIOS/UEFI.
Every `make` re-signs (automatically, as long as MOK.priv/MOK.der sit
in the package directory). Keep the key files private, NEVER commit
them. Status: `./sign-module.sh status`.

### DKMS: automatic rebuild on kernel updates (optional, recommended)

DKMS rebuilds xlcan.ko for every new kernel — and Ubuntu DKMS signs
at build time with the MOK from `/var/lib/shim-signed/mok/`. Since
your key (step above) is already enrolled, just copy it there — no
second enrollment reboot:

```
sudo apt install dkms
sudo install -D -m 600 MOK.priv MOK.der /var/lib/shim-signed/mok/

sudo cp -a . /usr/src/xlcan-0.20
sudo install -D -m 644 fw/cancase-openfw.bin /lib/firmware/
sudo dkms add -m xlcan/0.20
sudo dkms build -m xlcan/0.20            # signs automatically (MOK present)
sudo dkms install -m xlcan/0.20

sudo modprobe xlcan                    # from now on without the insmod path
```

From then on: kernel update -> DKMS builds and signs xlcan.ko on its
own, `sudo modprobe xlcan` is enough. The manual path (`make` +
`insmod`) keeps working in parallel; DKMS is the comfort path for
continuous operation.

## Testing (staged — KEEP THE ORDER, oracle stick at hand)

### D0 — protocol on the live device, WITHOUT the driver (mandatory gate!)

```
cd test/hardware
sudo python3 xlcan_probe.py            # identity + diagnostics
sudo python3 xlcan_probe.py --bitrate 500000 --tx 't1234DEADBEEF' --rx 10
```
Green = identity is exactly `openfw cancase-openfw v0.21`, ops 0x25/0x23/0x21 answer
cleanly. Only load the driver once D0 is green. (Before D0, if
needed: `sudo rmmod xlcan`.)

**Continuous operation without any kernel module** (the same loop the
driver runs later, just in Python): RX polling + 1-second diagnostics
cycle with ring-overflow detection, optional periodic TX — ONLY with
the oracle connected:

```
# listen for 30 s (oracle stick sends), 10 ms poll:
sudo python3 xlcan_probe.py --bitrate 500000 --monitor 30

# additionally send a frame every 0.5 s (oracle set to receive!):
sudo python3 xlcan_probe.py --bitrate 500000 --monitor 30 \
    --tx 't1234DEADBEEF' --tx-every 0.5

# check behaviour under sustained load (lower poll-ms, watch lost counter):
sudo python3 xlcan_probe.py --bitrate 500000 --monitor 10 --poll-ms 2
```
Output: `RX:` lines per frame, `DIAG:` lines per second
(rx/tx/busoff/ring/lost), and a final `SUMMARY` with frame rate and
losses. `lost > 0` means: firmware ring overflowed — on the driver
that shows up as `rx_dropped` (there, `fast_poll_ms=1` helps).
Ctrl-C aborts cleanly. The monitor is the best long-run firmware test
BEFORE the kernel module.

### D1-D5 — driver

```
# D1: build + load + check the kernel log
make && sudo insmod xlcan.ko && dmesg | tail -5

# D2: configure and start the interface
sudo ip link set can0 type can bitrate 500000
sudo ip link set can0 up
ip -details -statistics link show can0

# D3: reception (oracle stick sends frames onto the bus)
candump can0

# D4: transmission (oracle stick set to receive; SILENT bus if no oracle!)
cansend can0 123#DEADBEEF

# D5: statistics after traffic
ip -s link show can0
```

All of it in one go: `./test/hardware/xlcan_smoketest.sh` (runs D0-D2 and
stops before D3/D4, because the oracle check needs line of sight).

## Everyday usage

Regular SocketCAN: `cansend can0 123#DEADBEEF`, `candump can0`,
Python `python-can` with `SocketcanBus(channel='can0')`, C `sockio`,
Wireshark with canusb monitoring, etc. Bitrate as usual:
`sudo ip link set can0 down && sudo ip link set can0 type can
bitrate 250000 && sudo ip link set can0 up`.

Listen-only: `sudo ip link set can0 down && sudo ip link set can0
type can bitrate 500000 listen-only on && sudo ip link set can0 up`.

### Dual CAN channels (firmware v0.20 and xlcan v0.20)

One USB interface provides two independent SocketCAN netdevs, normally
`can0` and `can1`. xlcan v0.20 requires firmware v0.20 or newer; older
firmware is rejected at bind time instead of silently using an incompatible
OP 0x21 format. The bind log reports `FW v0.21, 2 Kanaele, bin-TX` with the current image
(the detected version is printed).

```bash
sudo ip link set can0 type can bitrate 500000
sudo ip link set can0 up
sudo ip link set can1 type can bitrate 500000
sudo ip link set can1 up

candump can0 can1
cansend can1 123#DEADBEEF
```

Both netdevs share the single bulk endpoint pair, command lock, RX worker,
and firmware RX ring. TX queues, bitrate/ctrlmode configuration, diagnostics,
error counters, and bus-off state are per channel. Op 0x23 routes TX by its
channel byte, op 0x21 routes received records by their existing channel byte,
and each op 0x46 diagnostic request carries its channel explicitly.

The CH1 engine-init values that are direct analogies to the proven CH0
sequence are marked `INTERPRETATION` in the firmware source. Software builds
and host tests pass; CH1 hardware validation remains a separate pending step.

### Binary TX (required with firmware v0.14)

xlcan v0.20 always uses the compact 16-byte binary payload of op 0x23 for
both channels. There is no ASCII op-0x20 path and no user-selectable TX
fallback. Both channels have the same TX pacing, reply-status handling,
and transport retry behavior. The bind log reports `bin-TX` together with
the detected firmware version and channel count.

### RX transport

xlcan v0.20 uses two preallocated bulk URBs and completion waits for the
hot op 0x21 round-trip: one OUT command URB and one IN reply URB, both
using heap buffers owned by the driver. This reduces per-poll URB
allocation overhead without changing the 20 ms RX timeout, adaptive
drains, or the 10 ms idle-wake cap. All other operations, including op
0x46 diagnostics, remain synchronous `usb_bulk_msg` transfers.

Since v0.20, OP 0x21 uses a 17 B OUT with `request_id`, `ack_request_id`
and `max_records`, plus a 9 B reply header. The driver keeps one outstanding
request, retries zero-byte timeouts at most three times with fresh IDs and
2 ms backoff, and ACKs only after the complete record batch has been
processed. Wrong IDs, partial replies and trailing bytes are fail-closed.
The SKB batch is fully allocated before any frame is delivered, so an
allocation failure cannot ACK a partially delivered batch. A short trailing
URB read rejects split coalesced bytes before delivery. If `netif_rx`
reports a drop, the reply is not ACKed; a byte-identical re-emission is
checked against the 16-record replica cache and already delivered records
are deduplicated before the remaining records are retried.

Firmware v0.15 drains an active reply with at most seven service passes
before fetching another command. If the reply is still active, command
fetch is deferred to the next poll instead of dropping the new reply. The
0.3 ms drain-gate timing is unchanged and also follows the final chunk of
a multi-chunk reply, preventing the next command from overtaking it; a
maximum-size 416-byte reply can add roughly 2–3 ms worst-case latency.

This is **not firmware push**: the engine exposes only bulk endpoints
0x01/0x81, and every 0x21 exchange remains command followed by reply.
The VN16xx RxEvtData-EP analysis is the reference for this engine
boundary; there is no unsolicited RxEvtData/push endpoint to consume.
The 0x21 record layout is unchanged. Each diagnostic cycle emits a
`dev_dbg` line with cumulative `RX-URB submitted=... timeouts=...`
counters for transport behavior checks in `dmesg`.

### RX timestamps

xlcan v0.20 correlates the firmware's 32-bit `ltick` counter (about
1330 Hz, with roughly 0.3% jitter) with `CLOCK_REALTIME`. Both CAN
channels share this one firmware counter and one correlation state.
Each received CAN frame gets a software `skb->tstamp`; signed 32-bit
tick deltas preserve the order and sub-poll spacing of records within
one op-0x21 reply, including counter wraparound. Frames in the first reply
use the host arrival time until the first reference has been established.

The correlation is re-anchored once per reply, not once per frame, so
clock drift is limited to approximately one poll interval. The tick-rate
estimate uses an EMA only for reply anchors more than 100 ms apart and is
clamped to the specified 625000–1250000 ns interval (800–1600 Hz). Accuracy is therefore limited
by the poll raster and USB delivery time: this is **not** a hardware
timestamp and there is no PHC/`hwtstamps` clock device.

The feature is enabled by default. For A/B measurements, disable it with
`sudo modprobe xlcan ltick_ts=0` or
`echo 0 | sudo tee /sys/module/xlcan/parameters/ltick_ts`.
Diagnostic `dev_dbg` lines report the estimated tick rate in Hz and the
number of reply re-syncs.

### Ctrlmode: loopback, listen-only and triple-sampling

With the required firmware v0.20 or newer, xlcan v0.20 offers `LOOPBACK`,
`3_SAMPLES`, `LISTENONLY`, and `BERR_REPORTING` without feature gates.
The modes are configured through the standard SocketCAN netlink interface:

```bash
# Loopback (firmware returns TX frames through op 0x21)
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 500000 loopback on
sudo ip link set can0 up

# Listen-only
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 500000 listen-only on
sudo ip link set can0 up

# Triple-sampling (only up to 500 kbit/s)
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 500000 triple-sampling on
sudo ip link set can0 up
```

Loopback uses SJA1000 MOD.STM together with CMR.SRR for transmission.
The SocketCAN kernel local loopback is always active. The firmware returns
own-TX frames through its normal RX path only when hardware loopback is
enabled. Since xlcan v0.20 the driver generates **no additional local TX
echo** (Option B). Consequently `candump` shows **2 frames with loopback
ON** (kernel echo + firmware echo) and **1 frame with loopback OFF**
(kernel echo only), unless the firmware RX ring overflows. Ring losses
remain visible in the loss/drop counters; TX completion via op 0x23 is
independent of echo delivery. Triple-sampling uses BTR1.SAM and is
rejected with `-EOPNOTSUPP` above 500 kbit/s.

### Bus-off recovery and error counters (xlcan v0.20 / firmware v0.20)

xlcan v0.20 requests the firmware **NOTIFY** policy through op 0x25
flags bit 1 = 0. A bus-off delta therefore puts the corresponding netdev
into `CAN_STATE_BUS_OFF`, stops its TX queue, and leaves recovery under
host control. Use the standard SocketCAN netlink operations:

```bash
# automatic recovery after 100 ms
sudo ip link set can0 type can restart-ms 100

# or manual recovery
sudo ip link set can0 type can restart
```

Recovery performs the proven full op-0x25 re-initialization through
`do_set_mode(CAN_MODE_START)`. The driver also implements
`do_get_berr_counter`: SJA1000 TXERR/RXERR are read from op 0x46 payload
bytes `[26]`/`[27]`, exposed as `berr-counter` by
`ip -details link show can0`. State reporting uses the CAN thresholds
96 (warning) and 127 (passive).

**Compatibility:** xlcan v0.20 accepts only firmware >= 0.20 and the fixed
42-byte op-0x46 reply layout. Older firmware is intentionally incompatible
with the new OP 0x21 Peek+ACK format. The v0.21 image has passed host tests,
fault-injection tests and two byte-identical normal release builds without
EP0/probe flags; hardware validation remains a separate pending step. V0.15's bounded reply draining
and v0.16's RX-drain bound remain unchanged.

### CAN error message frames (M4)

With the required firmware v0.20 or newer and xlcan v0.20, diagnostic
counter deltas are reported as SocketCAN error message frames, not only
as counters:

- **Bus errors:** `CAN_ERR_BUSERROR | CAN_ERR_PROT`. ECC codes 1/2/3
  map to `CAN_ERR_PROT_BIT`/`FORM`/`STUFF`. Code 4 uses
  `CAN_ERR_PROT_LOC_CRC_SEQ`, code 5 uses `CAN_ERR_PROT_LOC_ACK` plus
  `CAN_ERR_ACK`, and code 6 uses `CAN_ERR_PROT_LOC_INTERM`. ECC bit 4
  is the direction (1 = RX); the standard UAPI has no
  `CAN_ERR_PROT_DIR`, so TX is marked with `CAN_ERR_PROT_TX`.
- **Arbitration lost:** `CAN_ERR_LOSTARB`, with the ALC bit position
  in `data[0]` as specified by `linux/can/error.h`.
- **Data overrun:** `CAN_ERR_CRTL` with
  `CAN_ERR_CRTL_RX_OVERFLOW` in `data[1]`.
- **Warning/passive transitions:** threshold crossings at 96 and 127
  produce `CAN_ERR_CRTL` with the corresponding TX/RX `WARNING` or
  `PASSIVE` flags in `data[1]`.

If several events of one class arrive in a single diagnostic cycle,
the delta emits one frame using the latest ECC/ALC snapshot. To display
only error frames in human-readable form:

```bash
candump -e can0,0~0,#FFFFFFFF
```

Firmware older than v0.20 is rejected by xlcan v0.20; the current driver
always reads the fixed 42-byte ECC/ALC and counter layout.

## Module parameters (optional)

| Parameter | Default | Meaning |
|---|---|---|
| fast_poll_ms | 2 | worker poll interval under traffic (ms) |
| idle_poll_ms | 50 | worker poll interval when idle (ms) |
| diag_interval_ms | 1000 | op-0x46 diagnostics cycle (ms) |
| ltick_ts | 1 (on) | correlate RX software timestamps from firmware ltick |
| fw_load | 1 (on) | boot-code mode (config 1): load openfw automatically |

If rx_dropped grows under sustained load: `fast_poll_ms=1`.

## Troubleshooting

| Symptom | Meaning / remedy |
|---|---|
| `dmesg: active USB config 1 != 2 — no bind` | Only with `fw_load=0` or a missing `/lib/firmware/cancase-openfw.bin` (fail-closed, the log says which). Provide the file, replug |
| `dmesg: identity 'bootcode: ...' — no bind` | Boot code in config 2, but the load failed: post `dmesg` unfiltered from "new USB device" |
| `dmesg: FW v0.X zu alt` | xlcan v0.20 requires FW >= 0.20 for OP21 Peek+ACK; update `/lib/firmware/cancase-openfw.bin` and replug |
| `config switch to 2 failed: -N` | asynchronous switch refused; unplug + post a dmesg excerpt |
| `Desync (0x.. instead of 0x90), resync` | transport garbage; the driver drains by itself. If it repeats -> bulk wedge: replug + reload (proven cure), never keep poking blindly |
| `can0` missing after a reload | `sudo modprobe can; sudo udevadm trigger` or a short replug cycle; `dmesg` shows the bind-gate result |
| fwloader reports "Resource busy" | xlcan is bound: `sudo rmmod xlcan`, then start the tool |
| `insmod: Key was rejected by service` | Secure Boot: sign the module (section above / `sign-module.sh`) or disable Secure Boot in the BIOS |
| Compile errors | Send the kernel version. Tested against Ubuntu 7.0.0-48-generic (kernel 7.0); older 6.x kernels may need small API rollbacks (drop `const` on `do_get_state`, `clock.freq` -> `clock_freq`, add `.ndo_change_mtu = can_change_mtu`) |
| `ip: RTNETLINK answers: Invalid argument` on `up` | set the bitrate first (`type can bitrate ...`), see D2 |

**Never:** set_configuration by hand, send op 0x66, run the driver and
the fwloader at the same time. See docs/CONCEPT.md §6 (test discipline).

## Package contents

```
xlcan/
├── Makefile          out-of-tree Kbuild, signs automatically if an MOK is present
├── sign-module.sh    Secure-Boot signing (MOK init/enroll/sign/status)
├── dkms.conf          DKMS auto-build on kernel updates (README: DKMS)
├── xlcan.c            driver v0.20 (dual-channel, async Peek+ACK RX, ltick software timestamps, binary-only TX, ctrlmode, bus-off recovery, state/berr and CAN error frames, in-kernel firmware load)
├── README.md          this file
├── docs/
│   ├── CONCEPT.md     architecture, decisions, phases, limits
│   └── PROTOCOL.md    wire format (proven facts with sources)
├── fw/
│   └── cancase-openfw.bin   openfw v0.21 (37368 B,
│                            md5 a85793d985639ef1bd4e0265b54ea366)
└── test/
    └── hardware/
        ├── xlcan_probe.py       D0: userspace protocol check + monitor (pyusb)
        ├── xlcan_oracle.py      oracle stick counterpart (pyserial, raw)
        ├── xlcan_idle_flood.py  idle/flood diagnostic
        ├── xlcan_smoketest.sh   D0-D2, staged
        └── xlcan_abnahme_ch0.sh full CH0 hardware acceptance
```

Version: xlcan v0.20 with openfw v0.21 as the acceptance image (hard FW >= 0.20 bind gate, dual CAN channels, asynchronous OP21 Peek+ACK transport without firmware push, bounded FW reply drain and RX-drain limit, ltick-correlated software RX timestamps, binary-only op 0x23 TX, loopback/listen-only/triple-sampling ctrlmode, bus-off recovery, SJA1000 berr-counter and CAN error message frames; firmware identity prefix remains "openfw cancase-openfw") · Author: Eduard Bröcker · License: GPL-2.0
