# openfw firmware architecture

## Scope

This document describes the actual openfw v0.21 source structure, not an
idealized rewrite. The release image remains the pinned 37,368-byte build.
The Phase-D cleanup moved implementation-only declarations out of
`firmware/include/cancase/` without changing executable code.

## Layer diagram

```text
                         COMPOSITION ROOT
                    firmware/src/main.c
             task table, initialization, fw_ident
              /          |           |          \
             /           |           |           \
            v            v           v            v
   op_dispatch.c    candriver_*    led.c      board_hal.c
   command parser   CAN/SJA driver  clear      engine/PIO/AIC/WDT/ticks
   OP21 staging     core/tx/status  manager    and board bring-up
   backend vtable        |              |            |
       |                 |              |            v
       |                 |              |         MMIO
       |                 |              |
       |                 |              +--> private CAN event state
       |                 |                   and private LED registers
       |                 |
       |                 +----> board_hal.h/MMIO
       |
       +----> usb_transport.c
              command fetch, reply chunking
              and opaque 16-slot RX record ring
              (15 usable records)
              |
              +----> boot-code BC_RECV/BC_SEND/BC_DISPATCH

CAN RX path:
SJA -> candriver -> main task_can_rx -> op_dispatch on_rx
     -> opaque RX ring -> OP21 peek/staging -> matching ACK/commit
     -> usb_transport reply -> host
```

The arrows show calls or data dependencies. They are not a claim that all
legacy edges already conform to the rules below.

## Responsibilities and headers

| Layer | Implementation | Public interface | Private implementation |
|---|---|---|---|
| Composition | `src/main.c`, `src/startup.S` | `selftest.h` only for the optional selftest build | task table and `fw_ident` in `main.c` |
| Command parser/backend | `src/op_dispatch.c` | `include/cancase/op_dispatch.h`, `usb_backend.h` | `src/op_dispatch_internal.h` |
| USB transport | `src/usb_transport.c` | `include/cancase/usb_transport.h` | boot-code addresses and context in `usb_transport.c` |
| RX ring | `src/usb_transport.c` | opaque-record operations in `usb_transport.h` | storage, head/tail and stage lock in `usb_transport.c` |
| OP21 staging | `src/op_dispatch.c` | No public staging interface; reached through `usb_backend_t` | `src/op_dispatch_internal.h` wire constants/codecs and static staging state |
| CAN/SJA driver | `candriver_core.c`, `candriver.c` (frame data path: RX poll + TX send), `candriver_status.c` | `include/cancase/candriver.h` | `src/candriver_internal.h` |
| LED | `src/led.c` | `include/cancase/led.h` exposes only `led_task()` | `src/led_internal.h` |
| Board HAL | `src/board_hal.c` | `include/cancase/board_hal.h` remains broad; see remaining debt below | C-file helpers, while existing MMIO/engine declarations remain public |
| Diagnostics | `diag_legacy.c`, optional `ep0_probe.c`, optional `selftest.c` | diagnostic-only headers | explicit diagnostic entry points |

`src/candriver_internal.h`, `src/op_dispatch_internal.h` and
`src/led_internal.h` are private: SJA register maps, global `ctx`, reply
codecs, raw LED RMW macros and LED host hooks are no longer public headers.
SJA/HAL host hooks remain in `board_hal.h` under `HOST_TESTS`. Duplicate HAL
declarations and the duplicate public EP0-probe header were removed; the
probe interface remains private in `src/ep0_probe.h`. Host tests use `-Isrc`
for these private interfaces.

## Dependency rules

1. **Composition root:** only `main.c` wires tasks and modules together.
2. **Board HAL knows no USB:** `board_hal` must not include or call USB
   transport, command parser, backend, ring or LED code.
3. **USB transport knows no CAN and no commands:** it moves bytes and opaque
   records only. It must not include `candriver.h` or `op_dispatch.h`.
4. **Ring records are opaque below the parser:** the transport must not
   decode CAN IDs, DLC or channel fields. OP21 staging and ACK policy belong
   to the command layer.
5. **CAN may depend on HAL, not vice versa:** application code calls the CAN
   API; the CAN driver calls board services. SJA register definitions stay
   private to the CAN implementation.
6. **Parser depends downward:** dispatch may use CAN, HAL and USB transport.
   Those layers must not call dispatch or the backend vtable.
7. **LED public surface is minimal:** users call `led_task()`. Raw addresses,
   RMW operations, event timestamps and host mocks remain private.
8. **Diagnostics are explicit exceptions:** probe/selftest code must be
   separately selectable and must not become an accidental production
   dependency.

## Existing exceptions and remaining debt

These are object dependencies, not circular preprocessor includes. The
header include graph is acyclic.

- **HAL <-> CAN object cycle:** CAN calls HAL, while diagnostic H9 in
  `hal_init_step()` calls `sja_full_init()` (`src/board_hal.c`, H9 case).
  The call is reached through `diag_legacy.c`. Moving it behind a diagnostic
  interface is a functional refactor and is intentionally not hidden in a
  documentation/header-only change.
- **`main` <-> dispatch object cycle:** `main.c` references
  `usb_backend_slcan` and diagnostic setters; `op_dispatch.c` reads
  `fw_ident` defined in `main.c`. A separate identity object would remove
  this reverse edge in a future code refactor.
- **CAN/LED coupling:** CAN uses private raw LED macros and records events in
  `ctx`; `led.c` reads that state. This is source coupling, not a function
  symbol cycle. A future event interface should replace shared-state access.
- **Leaky HAL abstraction:** board restore code accesses SJA window registers
  and CAN code uses engine helpers. These are documented hardware-sequence
  exceptions, not permission for new direct MMIO in parser code.
- **Public HAL surface is still broad:** `board_hal.h` still contains the
  verified memory map and engine helpers required by current CAN code.
  Splitting public types from private MMIO definitions is remaining work.
- **Release is not diagnostic-free:** `diag_legacy.c` is linked in the normal
  image. `CANCASE_NO_SELFTEST` removes the cyclic selftest, and the normal
  build excludes `ep0_probe.c`; it does not remove every diagnostic op.

No functional cycle was “fixed” by changing include spelling. Such a change
would alter the approved image and requires a separate firmware brief,
new pin and reacceptance.

## Verification

The header-only cleanup passed all three firmware host suites and two
isolated release builds. Both images matched the repository binary with
`cmp`; MD5, SHA-256, ELF sizes, identity and diagnostic-symbol exclusions
are recorded in `firmware-build.md`.
