# xlcan — concept v0.1 (2026-12-21)

> **Historical design record (xlcan v0.1 / FW v0.2).** The ASCII TX and
> compatibility gates below describe that original implementation only.
> Current xlcan v0.16 requires FW >= 0.14, binary op 0x23 and configuration
> op 0x25; op 0x22 is reserved and must not be sent as a host command.
> Option B: the driver generates no local TX echo. The SocketCAN core local
> loopback remains always active; firmware hardware loopback adds an RX echo
> only when enabled (ON=2x, OFF=1x). See `PROTOCOL.md` and `../README.md`.

Linux SocketCAN netdev driver (`can0`) for the CANcase XL running
**openfw**. Modeled after candle/gs_usb in structure (netdev via
`can_priv`, `bittiming_const`, worker-based asynchronous operation),
NOT as a gs_usb fork: the CANcase XL boot code / USB engine cannot
accept EP0-OUT data stages in running mode (six-legs proof, m53-m58)
— hence the driver speaks the existing binary bulk command protocol
of the production firmware v0.2.

## 1. PROVEN (the basis of this design)

- The bulk command/reply protocol (ops 0x33/0x20/0x21/0x22/0x46) is
  end-to-end green (oracle stick, bridge, fw v0.2). Wire format:
  PROTOCOL.md.
- USB: VID 0x1248/PID 0x1001, EP 0x01/0x81, interface 0; the firmware
  runs in config 2, the boot code in config 1. set_configuration on
  the RUNNING firmware wedges the device (proven) -> forbidden; on
  the BOOT CODE the switch to config 2 is the proven path (loader
  open_device, driver v0.1r asynchronously via
  usb_driver_set_configuration).
- The `send_op` transport logic (0x90 marker scan, chunk accumulation,
  drain) is stable across 60+ runs.
- SJA1000 @ 8 MHz, bittiming limits tseg1 1..16, tseg2 1..8,
  sjw 1..4, brp 1..64 (gs-usb BT_CONST, verified in ep0_probe.c).
- Firmware RX ring: 16 slots, overwrites the oldest; the firmware
  auto-recovers on bus-off; TX is deferred until after the op-0x20
  reply.

## 2. Architecture

```
USB (0x01 OUT / 0x81 IN, bulk)
        |
        v
 xlcan_xfer() -- cmd_lock (mutex, serializes ALL ops)
        |
        v
 kthread "xlcan-worker" (one thread per device)
   |- TX: up to 16 frames/cycle from the skb queue -> op 0x20 (slcan ASCII)
   |       pacing: at least one frame time (~130 bits / bitrate) after TX
   |- RX: op 0x21 -> 20-byte records -> alloc_can_skb -> netif_rx
   +- Diagnostics: op 0x46 every 1000 ms
              |- rx counter delta > delivered frames -> rx_dropped
              |- busoff delta -> CAN_ERR_BUSOFF error frame
              +- last_tx_rc < 0 -> tx_errors
        |
        v
 netdev "can%d" (alloc_candev, ARPHRD_CAN)
   |- open: open_candev -> can_start -> do_set_mode(START) -> op 0x22
   |- start_xmit: queue (cap 64), wake the worker
   |- do_set_bittiming: op 0x22 (nominal bitrate)
   |- do_set_mode(STOP): host side only (see limits)
   +- echo: own TX frames via netif_rx (candump sees them)
```

**Bind gates (protection for boot code/loader, same VID/PID!):**
1. active USB config == 2, otherwise -ENODEV with a log line.
2. op-0x33 identity contains `openfw`, otherwise -ENODEV.
The boot code (config 1) is never bound this way; the fwloader stays
in charge. After a firmware start the running image serves
config 2 -> the driver binds automatically (udev).

**Serialization:** all commands run under `cmd_lock`. The worker and
the netdev ops (rtnl context) share the USB device.
**Resync:** on desync (0x90 marker missing) or an op mismatch the
driver sets `need_drain`, drains 2 idle reads, then the next command
proceeds normally. Known failure mode bulk wedge (transport dead):
the cure is replug (-> boot code) + reload or a cold boot; the driver
reports errors via dev_err_ratelimited instead of writing blindly on.

## 3. Design decisions

| Decision | Rationale |
|---|---|
| Bulk protocol instead of gs_usb | EP0-OUT engine limitation proven (6/7); fw v0.2 usable unmodified, zero firmware risk in phase 1 |
| Polling instead of RX push | fw v0.2 only has command/reply; an URB interrupt push is a firmware extension (phase 2) |
| ASCII slcan TX (op 0x20) | proven path (end-to-end, all tests); binary TX op 0x23 only planned as a firmware extension |
| kthread instead of URB completion | usb_bulk_msg in tasks is the proven bridge pattern; less URB machinery, no risk from firmware pacing (~0.3 ms drain gate) |
| TX pacing of one frame time | the SJA1000 has a single TXB; fw v0.2 does not queue; status 1 (busy) -> requeue the frame. Prevents silent frame loss |
| Nominal bitrate to the firmware | the firmware derives BTR0/BTR1 itself; `use_raw_btr` already exists in can_config_t for phase 2 |
| Diagnostics deltas instead of absolute values | firmware counters run since firmware start, even while `ip link down`; deltas are correct |
| Echo via netif_rx | candump shows own TX frames (the standard CAN experience); the firmware has no hardware echo |

## 4. Limits of v0.1 (deliberate, documented)

- **MODE_STOP is host-side only:** the controller stays on the bus
  (op 0x22 has no "off"; the 0x22 flags bit 1 is unused in fw v0.2 —
  a firmware extension for phase 2).
- **No hardware filter:** the firmware sets acceptance mask 0xFFFFFFFF;
  software filtering is done by the SocketCAN stack (CAN_RAW_FILTER).
- **Sample point chosen by the firmware:** the driver only prescribes
  the bitrate; the firmware picks BTR itself (same bitrate, possibly a
  different sample point than the kernel layout computes).
- **RX loss under sustained load:** 16-slot ring + 2 ms poll interval
  -> saturation around ~8000 frames/s; the driver counts losses as
  rx_dropped (op-0x46 delta) and warns.
- **No berr counter, no ltick timestamp** (frame time is host receive
  time) — both phase 2.
- **CAN_CH1 not claimed** — fw v0.2 supports CH0 only.

## 5. Phases

- **Phase 1 (v0.1, this package):** driver against fw v0.2 with zero
  firmware changes. Staged testing D0-D5 (smoke test).
- **Phase 2 (firmware extension, on demand only, documented instead of built):**
  - op 0x23 binary TX (can_frame directly, ~20 B instead of ASCII overhead)
  - op-0x22 flags bit 1 "open" -> a real MODE_STOP (controller off-bus)
  - use_raw_btr -> adopt kernel BTR1/BTR0 exactly
  - RX push (interrupt-IN URB) instead of polling + avoid ring overflow
  - berr counters (SJA1000 REC/TEC) in op 0x46 -> ip -details
  - CAN_CH1 as a second netdev
- **Phase 3 (candle-level):** ltick calibration against the host
  clock, restart-ms policy, optional CANFD-like extensions if the
  CPLD/FPGA side ever supports more (OPEN, unclear).

## 6. Risks & test discipline (project record)

- ONE test per run, break nothing, no CAN TX without the oracle.
- D0 (xlcan_probe.py, userspace) MUST be green before the driver is
  loaded. The probe uses the same transport logic as the driver —
  a green D0 means: the protocol is alive.
- No set_configuration on the RUNNING firmware (the driver only
  switches asynchronously from the boot code in config 1 to 2,
  proven in v0.1r), no op 0x66.
- Bulk wedge: the cure is replug + reload or a cold boot, never keep
  poking blindly.
- Do not leave the driver loaded when fwloader/ep0_probe should run
  (the kernel occupies interface 0 otherwise; the fwloader needs the
  usbfs detach). `sudo rmmod xlcan` first.

## 7. OPEN

- RESOLVED 2026-12-26 (phases 1/3, V1/V2): **Loopback-ON-2x** is correct
  SocketCAN behavior: always-active kernel local loopback plus the additional
  firmware hardware-loopback RX record when enabled. Evidence: probe ON=1x,
  probe OFF=0x, driver ON=2x, driver OFF=1x. No firmware or driver behavior
  fix is required; acceptance stage 9 expects ON=2x and OFF=1x.
- ~~target kernel version~~ RESOLVED (2026-12-22): Ubuntu 7.0.0-48-generic
  (kernel 7.0). Three API adjustments in v0.1d: `.ndo_change_mtu`/
  `can_change_mtu` dropped (the kernel checks MTU via min/max_mtu),
  `do_get_state` now takes `const struct net_device *`, `can_priv.clock_freq`
  -> `can.clock.freq` (grouped struct can_clock). Other OPEN points
  remain.
- RESOLVED 2026-12-22: usb_bulk_msg with stack buffers — kernel 7.0
  warns ("transfer buffer is on stack", hcd.c map_urb_for_dma) and
  returns -EAGAIN (-11), which made op 0x33 fail in the probe. v0.1g:
  all transfer buffers (cmd/reply/drain) moved into the heap-allocated
  priv structure (alloc_candev), used under cmd_lock.
- Whether the firmware `state` byte (0x46[3]) can take values other
  than 4 during operation (enum in candriver.h, outside the reference
  sources).
- Whether the CPLD/FPGA side can do more than SJA1000 CH0 for phase 3.
