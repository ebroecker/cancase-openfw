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

## TEC/REC & Bus-Off — audit and TX-completion diagnostic

### PROVEN

- Acceptance run 10 had the cable verifiably disconnected and approximately
  600 `cansend` attempts, while the SJA TXERR value reported through op 0x46
  stayed at zero for 20 s and the interface remained ERROR-ACTIVE.
- Before this branch, `can_send_frame_capped()` returned immediately after the
  CMR write. It did not evaluate TCS, TI, BEI, or ECC, so `last_tx_rc = 0`
  proved submission only, not a completed or acknowledged transmission.
- AN97076 section 5.2.1 permits writes to TXERR/RXERR only in Reset Mode.
  The repository and FPGA reference describe memory-mapped SJA1000 controllers
  at `0x03000000` and `0x03000100`; they are not a firmware-emulated counter
  model. No software `+8`/shadow-TEC was implemented.
- Op 0x46 byte `[3]` previously contained the lifecycle state (`4` =
  OPERATIONAL), not the CAN error state. This explained the ambiguous
  `state=4` probe output.

### IMPLEMENTED IN THIS BRANCH

- After CMR, the firmware polls SR.TCS/SR.BS for at most ten 1-ms intervals.
  It then captures ALC/ECC before IR, followed by SR/TXERR/RXERR. A single
  shared sampler contains the only IR read, so completion and status decoding
  cannot clear or count the same event twice.
- `last_tx_rc` now reports the completion result: 0 only for TCS+TI below
  error-passive (TEC/REC < 128, including WARNING); -2 for TBS timeout before CMR;
  -3 for completion timeout;
  -4 for BEI; -5 for SR.BS; -6 when TCS has no valid success indication.
  Error-passive TCS/TI is treated as an abort, never as success (project
  evidence v0.99). TI without TCS is also an abort, not a timeout. A confirmed
  TCS+TI below error-passive is not vetoed by a potentially unrelated pending BEI;
  the BEI event is still counted. In that first step a completion timeout
  could still leave hardware auto-retry running; the v0.9 follow-up below
  adds one bounded abort after the timeout snapshot.
- Optional op 0x48 returns one RAM-only, 16-B trace snapshot with sequence,
  SR, IR, ECC, CAN error state, TEC before/after, RXERR after, completion RC,
  and poll count. The probe logs it after every periodic TX and in every DIAG
  cycle. Op 0x46 remains exactly 42 B; its byte `[3]` now reports
  ACTIVE/PASSIVE/BUS-OFF and byte `[24]` retains the lifecycle state. The
  driver's existing lifecycle check now reads `[24]`; its counter and bus-off
  deltas are unchanged.
- That first diagnostic step made no TEC/REC write, software shadow counter,
  RXERR initialization change, USB-transport constant change, or firmware
  identity change. The v0.9 follow-up below intentionally changes the first,
  third, and last of those points within the reviewed reset/init scope.

### VERIFICATION (SOFTWARE ONLY)

- `make -C firmware test BUILD=build-tx`: all three host suites report
  `ALL PASS`, including success, BEI with a mocked hardware TEC step,
  completion timeout, TI-without-TCS abort, pending-BEI precedence,
  bus-off priority, the 96/128 warning/passive boundary, error-passive abort,
  and TBS timeout.
- `make -C firmware probe-build BUILD=build-tx`: successful with
  arm-none-eabi-gcc 14.2.1. Experimental image: 55768 B, MD5
  `efd28a319b546b103321c8e9db122436`, identity
  `openfw cancase-openfw v0.8`. At that step it had not been copied into the
  release firmware directory; it is superseded by the v0.9 image below.
- The xlcan v0.9 module builds successfully from a temporary source copy.
  The in-repo Kbuild directory contains root-owned artifacts, so the direct
  in-repo build could not overwrite them without elevated permissions.

### v0.9 follow-up — REC clear and bounded retry abort

#### PROVEN (probe run 22:07)

- The node started a session in ERROR-PASSIVE with `RXERR=129` (`0x81`).
  This old value survived every re-initialization because `sja_full_init()`
  cleared only TXERR.
- With the cable disconnected, the first TX showed `sr=0x60` (TS+ES), TCS
  never asserted, `err=1`, and TEC `0 -> 0` while TS was active. CMR.TR
  automatic retransmission continued indefinitely and blocked the TX buffer
  for subsequent frames until re-initialization.
- The causal chain is REC persistence -> ERROR-PASSIVE -> ACK failures add
  `+0` to TEC in that state -> TEC remains zero and BUS-OFF is unreachable.
  This explains runs 8/9/10 without implicating the hardware TEC, which is
  healthy.

#### FIX IN FW v0.9

- `sja_full_init()` now clears both TXERR and RXERR in Reset Mode, directly
  in the existing initialization block. AN97076 section 5.2.1 permits these
  writes there; a defined channel start requires both counters at zero.
- Only the completion-timeout branch (`rc=-3`, polls exhausted, no TCS and no
  BS) issues one CMR.AT after the trace snapshot. This releases automatic
  retransmission so the next TX can obtain TBS again. The trace keeps its
  pre-abort SR/IR/ECC values, `rc=-3`, and the original poll count. OK,
  abort-indication, BEI, and bus-off branches are unchanged; there is no new
  retry policy and no state re-init.
- The identity is now `openfw cancase-openfw v0.9` and `v0.9-selftest`.
  Project convention: every firmware behavior change requires an identity
  version bump; different behavior must never share the same identity.

#### EXPECTED HARDWARE RESULT (not yet proven)

- With the cable disconnected, failed transmissions should raise TEC by
  approximately 8 per TX (`0 -> 8 -> 16 -> ...`). ERROR-PASSIVE is expected
  at TEC >= 128 and BUS-OFF at the CAN confinement threshold 256, reported as
  SR.BS/`err=2` (the SJA TXERR register can read 127 at bus-off).
- The first unacknowledged frame should end with the single CMR.AT after its
  timeout; subsequent frames should obtain TBS instead of remaining blocked.

#### SOFTWARE VERIFICATION

- `make -C firmware test BUILD=build-tx`: all three host suites report
  `ALL PASS`. The existing init test proves TXERR `0x60 -> 0` and RXERR
  `0x81 -> 0`; the completion tests prove CMR.AT only after the timeout and
  no additional abort in the OK, BEI, or abort-indication branches.
- `make -C firmware probe-build BUILD=build-tx`: successful with
  arm-none-eabi-gcc 14.2.1. Image: 55844 B, MD5
  `9c2821b042ec0372d1612c3da277fafc`, identity
  `openfw cancase-openfw v0.9`.

### OPEN

- Post-fix hardware acceptance is still required. The identity gate must
  report v0.9 before flashing the reviewed image. With the driver unloaded
  and cable disconnected, run
  `python3 xlcan_probe.py --bitrate 500000 --monitor 20 --tx "t1231AA" --tx-every 0.1`.
  Compare each TXTRACE sequence and the DIAG lines against the expectations
  above before changing any engine or transceiver configuration.
- The completion wait can delay the cooperative RX poll by up to 10 ms per TX.
  RX latency/overrun behaviour under sustained traffic must be measured before
  release; no timing claim is made here.
- `busoff_count` still increments only after `can_busoff_recovery()`. With
  NOTIFY policy, a persistent SR.BS therefore does not create a new counter
  delta for the driver's existing bus-off path. This pre-existing M2 issue is
  related but was not changed in this TX-completion branch; byte `[3]` now at
  least reports BUS-OFF directly while SR.BS is set.
- The driver still counts a negative `last_tx_rc` only when its value changes;
  consecutive identical failures can therefore be coalesced or missed between
  DIAG polls. This pre-existing accounting limitation was not changed. Op 0x48
  now provides a sequence number for a future event-based accounting fix.
