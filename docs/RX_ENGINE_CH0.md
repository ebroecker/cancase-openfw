# CH0 RX engine-input investigation (2026-12-22)

## Result

**PROVEN: the physical CH0 RX path works. The suspected missing engine-input
link is not present in the valid test setup. No firmware or engine-register
change is justified by this investigation.**

A separate op-0x22 re-initialization failure remains **OPEN** and must not be
confused with physical RX reception.

## Probe fix

`kernel/xlcan/test/xlcan_probe.py` now evaluates the op-0x22 result byte at
`reply[16]`, after checking that the 16-byte reply header and one payload byte
are present. The previous check used `reply[2]`, which is a header field.

A live success result for op 0x22 could not be obtained in this session because
of the separate re-init failure below. The firmware handler confirms that its
result is written to payload byte 0 (`reply[16]`): 0 = success, 1 = init error,
2 = invalid channel.

## Valid RX measurement

**Test setup — PROVEN:**

- Firmware: `openfw cancase-openfw v0.8`, 53776 B, MD5
  `22df64b376812bd401972e966746ccac`.
- CH0 on the CANcase was explicitly connected to the oracle before this run.
- The oracle preflight was green (C/S6/O/F), followed by 20 frames with ID
  `0x7A1`, DLC 8, at 0.05 s intervals.
- The firmware had initialized CH0 automatically to 500 kbit/s with accept-all.
  This run intentionally did **not** issue op 0x22; see the open issue below.
- Identity used up to four attempts, matching the documented post-start toggle
  drop rule. The first attempt can be lost without the device being dead.

**Results — PROVEN:**

| Measurement | Result |
|---|---:|
| Oracle frames sent | 20 |
| Records received through op 0x21 | 20 |
| Sequence numbers received | `00` through `13`, each exactly once |
| Firmware `rx_count` | `0 -> 11 -> 20` |
| Final ring state | `h=4, t=4, used=0` |
| Final `hal_rc / restore_err / can_init_rc` | `0 / 0 / 0` |

The monitor printed `SUMMARY: 20 Frames empfangen` and also `1 Frames verloren
(Ring-Overflow)`. The latter is a **monitor accounting artifact**, not a lost
CAN frame: at the intermediate DIAG, `rx=11`, ten records had been delivered,
and `ring=11/10/1` showed that the eleventh record was still queued. The next
drain delivered it and all remaining records. The raw sequence proves 20/20
reception. The monitor formula does not subtract the change in queued records.

The final DIAG also reported `RXERR=108`, `bus_error_count=2`,
`overrun_count=1`, and `last_ecc=0xA2`. These values are recorded as measured;
their exact event history is **OPEN**. They do not alter the directly observed
20/20 record sequence.

## Engine-register comparison

**PROVEN:**

- The physically RX-proven historical source `48e6abc` and the initial source
  of this repository (`886b7c7`) have byte-identical `candriver.c` and
  `board_hal.c` files. That historical source has documented physical RX 10/10
  evidence.
- CH0 still uses GLUE+0x0A `&= 0xFFF0`, e6 bit `0x10`, GCH(0)+0x0C bit
  `0x0001`, GCH(0)+0x06 = `0x0004`, the established warm values, and the
  established direction masks.
- Later dual-channel changes parameterize these accesses but preserve the CH0
  values when CH1 is off.

The older Stage-19/20 listing has some ordering and doorbell differences from
the current factored "bare" sequence. Changing those writes now would be a new
experiment, not an evidence-based fix: the current source family already has
positive physical-RX evidence, and the valid run above receives every frame.

## Separate OPEN issue: op-0x22 re-init

**PROVEN in the manual-loader setup:** after a successful RX run, one op-0x22
request for 500 kbit/s/CH0 received no reply. Four subsequent op-0x33 retries
and one op-0x46 request also received no reply (log timestamp 18:04:36 local
time). Earlier attempts showed the same failure pattern.

**INTERPRETATION:** the full second `can_init_channel()` after the automatic
initialization in `main.c` is a separate suspect. The historical physical-RX
runners did not issue op 0x22; they relied on the automatic 500 kbit/s init.
This issue needs its own before/after register trace and must not be "fixed"
by changing unrelated RX or USB-transport constants.

## Invalid evidence excluded

Earlier zero-RX measurements in this session were made while CH0 was not
connected to the oracle. They, including their error-counter readings, are
excluded from the conclusion. A preparation build without `EP0_PROBE` was
created for A/B diagnosis but was not needed and was not flashed. The release
image and firmware identity remain unchanged.

## TX-TEC-Trace

**BEWIESEN (acceptance run 8):** with the CAN cable disconnected and normal
mode confirmed (no `EACCES`), approximately 600 `cansend` attempts over 20 s
did not reach BUS-OFF. The driver-reported `berr-counter` kept TXERR at 0 for
the complete interval. The driver reads this value from op-0x46 payload byte
`[26]`; RXERR is payload byte `[27]`.

**INTERPRETATION:** the firmware path was reviewed and found consistent:
`can_get_status()` reads SJA_TXERR at register `0x0F`, and the op-0x23 handler
sends its reply before deferred `can_send_frame()` without re-initialization
or a TEC clear. Separating the driver deferred-TX path from the SJA/engine TX
path remains open. The probe monitor and its final op-0x46 summary now log
TXERR/RXERR directly from payload bytes `[26]`/`[27]`.

**OFFEN:** the result of the monitor TX experiment is still pending. It is to
be run with the driver unloaded and the cable disconnected:

```bash
python3 xlcan_probe.py --bitrate 500000 --monitor 20 \
    --tx "t123AA" --tx-every 0.1
```

The DIAG comparison of `tx`, `txerr`, `last_tx_rc`, and `busoff` will distinguish
firmware/SJA transmission from the driver deferred-TX path, a TBS timeout, and
a driver state-mapping issue.
