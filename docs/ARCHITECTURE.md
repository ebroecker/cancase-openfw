# Architecture of the cancase-openfw stack

```
             Linux userspace                Linux kernel
  ┌────────────────────────────┐   ┌──────────────────────────┐
  │ candump / cansend / python-can│   │ kernel/xlcan (can0 + can1) │
  └──────────────┬─────────────┘   └────────────┬─────────────┘
                 │ SocketCAN                       │ bulk command protocol
  ┌──────────────┴─────────────┐                  │ (ops 0x21/0x25/0x23/0x46)
  │ lib/python (fwloader)     │                  │
  │ boot load path: 0x33/0x41 │                  │
  │ 0x40/start (boot code only)│                  │
  └──────────────┬─────────────┘                  │
                 └───────────────┬────────────────┘
                                 ▼
                   ┌─────────────────────────┐
                   │ CANcase XL (openfw, RAM) │
                   │ config 2, EP 01/81 bulk │
                   │ SJA1000 @ 8 MHz          │
                   └──────────────┬──────────┘
                                  ▼  CAN-H / CAN-L
```

## Layers

1. **lib/ (host library)** — talks to USB directly (pyusb). Two views
   of the same device: the boot load path (config 1/2, RAM download,
   start) and the operational path (op 0x33 identity). Any custom
   firmware can be loaded into RAM and started without touching flash.

2. **firmware/ (openfw)** — free standard application: superloop,
   binary bulk command protocol, SJA1000 CAN driver, automatic
   bus-off recovery. RAM-resident; identifies itself via op 0x33 as
   `openfw cancase-openfw v0.15`.

3. **kernel/xlcan** — SocketCAN netdevs on top of openfw v0.14 or newer:
   bind gates on the firmware identity prefix and version, automatic load
   on plug-in (request_firmware), worker-based asynchronous operation.
   Details: `kernel/xlcan/docs/`.

## Device state model

| State | USB config | answers | transition |
|---|---|---|---|
| Boot code (factory state after replug) | 1 | `bootcode:` | loader/kernel module downloads image to RAM |
| openfw running | 2 | `openfw cancase-openfw …` | replug -> back to boot code |

The config 1 -> 2 switch happens on the boot code only; the running
firmware does not re-enumerate (details: docs/PROTOCOL.md).

## Proof methodology / test discipline

Staged tests (D0 userspace -> D1-D5 kernel); the counterpart is a
second CAN controller ("oracle"). No CAN TX without a receiving
side, one test per run. Details: kernel/xlcan/docs/CONCEPT.md §6.
