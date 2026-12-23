# CH0 RX engine-input investigation (2026-12-22)

> **FW-v0.14-Update:** Configuration now uses op 0x25. Op 0x22 is reserved
> and must never be sent as a host command. References to op 0x22 below are
> historical records of the earlier investigation.

## Result

**PROVEN: the physical CH0 RX path works. The suspected missing engine-input
link is not present in the valid test setup. No firmware or engine-register
change is justified by this investigation.**

FW v0.14 moves configuration to op 0x25 and reserves op 0x22. Op 0x25
hardware acceptance remains pending and is independent of physical RX
reception.

## Probe fix

`kernel/xlcan/test/xlcan_probe.py` now evaluates the op-0x22 result byte at
`reply[16]`, after checking that the 16-byte reply header and one payload byte
are present. The previous check used `reply[2]`, which is a header field.

A live success result for op 0x22 could not be obtained in this session because
of the historical re-init failure below. The firmware handler confirms that its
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
  This run intentionally did **not** issue op 0x22; see the historical issue below.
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

## Former op-0x22 re-init wedge — FW v0.11 fix

**PROVEN in the manual-loader setup:** after a successful RX run, one op-0x22
request for 500 kbit/s/CH0 received no reply. Four subsequent op-0x33 retries
and one op-0x46 request also received no reply (log timestamp 18:04:36 local
time). Earlier attempts showed the same failure pattern.

**INTERPRETATION:** the full second `can_init_channel()` after the automatic
initialization in `main.c` is a separate suspect. The historical physical-RX
runners did not issue op 0x22; they relied on the automatic 500 kbit/s init.
This issue needs its own before/after register trace and must not be "fixed"
by changing unrelated RX or USB-transport constants.

### FW v0.11 sequence and error safety

- Re-initialization from any state other than OFF/STOPPED now performs
  `CMR.AT -> transceiver disable -> 50 ms` before `sja_full_init()`. First
  initialization from OFF remains without this teardown.
- Every `sja_full_init()` error sets `CAN_ST_STOPPED`. After the firmware's
  own IER write, the common error exit first writes IER=0 and clears the SJA
  AIC before returning, preventing an interrupt storm in the superloop.
- Target init gates retain their previous direct, unpaced accesses. Only the
  host mock routes them through fault-injection hooks.
- Host tests verify teardown order, CDR and RM-leave cleanup, and no teardown
  from OFF. All host suites and AddressSanitizer runs report `ALL PASS`.
- Release image: 57420 B, MD5
  `246e9f2866343b2ace0056dae50fc15a`, identity
  `openfw cancase-openfw v0.11`. Repeated-0x22 and full hardware acceptance
  remain pending; no hardware success is claimed here. The acceptance script
  pins this image and requires an explicit v0.11 bind identity.

## FW v0.12 stall self-heal and error-model fixes

- **0x24 versus full init:** op 0x24 uses paced `SJA_WRITE` accesses, touches
  only MOD/TEC/REC, leaves reset mode immediately after the counter writes,
  and does not change the transceiver. The full init previously wrote TEC/REC
  directly through `can[]`, with CMR/IER/OCR/CDR/filter/BTR accesses around
  them and engine/transceiver start afterwards. V0.12 keeps those other init
  steps unchanged but uses the paced 0x24 counter-access path plus readback.
  A mismatch causes exactly one reset-mode toggle and write retry; a second
  mismatch fails init through the existing IER/AIC cleanup path.
- The existing 10 x 1 ms completion poll is unchanged. Its timeout/BUS path
  without TCS now issues CMR.AT and polls up to 10 x 1 ms for `TBS=1 && TS=0`.
  If that fails, one bounded escalation performs CMR.AT, transceiver disable,
  50 ms wait, re-enable, and a second verify. The trace and rc retain the
  pre-heal verdict; there is no heal loop.
- TX success is now `TCS && TI && TEC<128`. REC no longer vetoes TX success
  and continues to affect only the reported error state. Thus a confirmed
  frame with REC>=128 returns `rc=0` while the status can remain ERROR-PASSIVE.
- IER changed from `0xA7` to `0xA3`, removing EIE. Error-warning information
  remains available through op-0x46 polling; re-enabling EIE needs a separate
  AIC review.
- Release image: 58400 B, MD5 `74992a42c9ba1bf596c79e9beb2d60ef`, identity
  `openfw cancase-openfw v0.12`. All host suites and `probe-build` pass.
  Hardware tests E-T0 through E-T5 remain pending; no hardware healing is
  claimed by this software-only change.

## FW v0.13 post-start verification and final stall escalation

- **Hardware evidence from the first v0.12 acceptance:** REC clearing and
  the REC-independent TX success verdict work. TEC could nevertheless be
  nonzero after later init steps even though the earlier RM readback was
  zero. False completion was disproved: cable disconnected returns `-3`,
  and reconnecting the cable returns `rc=0` in one poll.
- **Source analysis:** `engine_channel_start()` and the HAL warm-value path
  contain no CMR.TR and no direct TXERR write. An isolated `diag_legacy.c`
  comment calls `0x1c` a TXERR RM alias, but there is not enough evidence
  to change the register model based on that comment alone. The alias
  remains unchanged and the operational state is measured directly.
- After every `engine_channel_start()`, v0.13 reads TEC and REC live outside
  reset mode. A nonzero value permits exactly one RM-toggle/clear/RM-exit
  retry followed by another live read. Persistent mismatch returns the
  distinct `can_init_rc=-2` through op-0x46 payload byte `[2]`; op 0x22 keeps
  its generic nonzero reply. The failure path clears IER/AIC, disables the
  transceiver and forces RM for STOPPED; if RM cannot be established, OFF
  blocks further SJA access. Bus-off recovery uses the same gate and the
  automatic caller records its result in op-0x46 payload byte `[2]`.
- **Selected lone-node option (b):** after the existing AT verify and the
  teardown/re-enable verify both fail, exactly one final RM toggle is
  allowed. RM is left again before a third bounded TBS/TS verify. There is
  no heal loop and the trace/rc remain the pre-heal values. If the toggle or
  final RM exit fails, no third "operational" verify runs; the common failure
  stop disables IRQ/transceiver and establishes RM/STOPPED or the OFF fallback.
  This is an intrusive configuration change and is restricted to the existing
  `-3`/`-4` path without TCS/BS. Host mocks cover healing and persistent lock;
  hardware effectiveness is not yet claimed.
- Correction for the trace interpretation: `ir=0x80` is EWI in the current
  register model, not BEI (`0x20`).
- The post-BUS-OFF USB `EPROTO` observation remains **OPEN**. Reproduce
  without touching the device and capture dmesg before/after; no transport
  code was changed for that unproven correlation.
- Release image: 59288 B, MD5 `cd241b6dd1efe9acd1765a8c8ace821c`, identity
  `openfw cancase-openfw v0.13`. The v0.13 identity is used because the
  existing driver accepts only strict major.minor tokens; the development
  branch remains `feat/fw-v0.12.1`. Host tests, ASan/UBSan and `probe-build`
  pass. Hardware re-acceptance with a properly terminated bus remains pending.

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
- Before the 22:30 follow-up, only the completion-timeout branch (`rc=-3`,
  polls exhausted, no TCS and no BS) issued one CMR.AT after the trace
  snapshot. The current rule additionally covers the BUS verdict as described
  below. The trace always keeps its pre-abort values and poll count; there is
  no state re-init.
- The identity remains `openfw cancase-openfw v0.9` and `v0.9-selftest` for
  the explicitly reviewed 22:30 repair. Protocol/interface changes require an
  identity version bump and different protocol behavior must never share an
  identity. This repair is an explicit exception to the general behavior-change
  bump rule; the strict driver token parser also rejects a `v0.9.1` suffix.

#### INITIAL EXPECTATION (superseded by the 22:30 proof)

The BUS-OFF-via-cable-disconnect expectation below was disproved by the
22:30 run; see the current proof and expectation in the next section.

- With the cable disconnected, failed transmissions should raise TEC by
  approximately 8 per TX (`0 -> 8 -> 16 -> ...`). ERROR-PASSIVE is expected
  at TEC >= 128 and BUS-OFF at the CAN confinement threshold 256, reported as
  SR.BS/`err=2` (the SJA TXERR register can read 127 at bus-off).
- The first unacknowledged frame should end with the single CMR.AT after its
  timeout; subsequent frames should obtain TBS instead of remaining blocked.

#### SOFTWARE VERIFICATION (initial v0.9 step)

- `make -C firmware test BUILD=build-tx`: all three host suites report
  `ALL PASS`. The existing init test proves TXERR `0x60 -> 0` and RXERR
  `0x81 -> 0`; the completion tests prove CMR.AT only after the timeout and
  no additional abort in the OK, BEI, or abort-indication branches.
- `make -C firmware probe-build BUILD=build-tx`: successful with
  arm-none-eabi-gcc 14.2.1. Image: 55844 B, MD5
  `9c2821b042ec0372d1612c3da277fafc`, identity
  `openfw cancase-openfw v0.9`.

### 22:30 follow-up — BUS abort and probe EOVERFLOW

#### PROVEN (probe run 22:30)

- One automatic-retry TX raised TEC from 0 to 128 in +8 steps until
  ERROR-PASSIVE. RXERR was subsequently reduced to 0 by 170 received frames.
- At the error-passive saturation point, a lone node's ACK failures add no
  further TEC. BUS-OFF therefore cannot be induced by cable disconnect alone;
  this is correct CAN behavior, not a counter defect. Bus-off induction
  requires a dominant disturbance.
- A BUS verdict (`rc=-4`, `ir=0xA4` = EWI+BEI+DOI) occurred with TCS never
  set. Automatic retransmission kept the TX buffer locked, `trace_seq`
  stopped advancing, and subsequent TX attempts failed with TBS timeout `-2`.
- A full RX ring returned ten records in a 217-B op-0x21 reply. Reading with a
  fixed 64-B buffer ended exactly on a full USB packet without a short-packet
  terminator and raised unhandled libusb EOVERFLOW (errno 75) at 22:30:43.

#### FIX

- The CMR.AT gate now covers `CAN_TX_ERR_COMPLETION_TIMEOUT` and
  `CAN_TX_ERR_BUS`, but only with `polls == CAN_TX_COMPLETION_POLLS`. A BUS
  verdict without TCS still means that the transmission is in automatic
  retry; the abort releases the TX buffer for the next TX. OK and
  NOT_CONFIRMED are explicitly excluded because their transmission has ended.
- `xlcan_probe.py` now reads `REPLY_CAP - len(buf)` instead of exactly 64 B.
  On errno 75/Overflow it performs a bounded 512-B drain and repeats only a
  side-effect-free operation (`0x33`/`0x48`) exactly once after a clean
  timeout. Consumptive or state-changing ops are not reissued: `0x21` consumes
  RX records, `0x46` reads clear-on-read IR, `0x22` re-initializes, and `0x23`
  transmits. A second overflow is also drained. An unsuccessful drain marks
  the device desynchronized and blocks further commands until a later bounded
  drain completes cleanly. A second overflow, an unsuccessful drain, an
  invalid reply length, or a full/incomplete reply returns `None` rather than
  an unhandled traceback, a zero-size read, an endless retry, stale same-op
  data, or data passed to the record parsers. Marker, op-echo, and valid-length
  checks are unchanged.

#### EXPECTED HARDWARE RESULT (not yet proven)

- Every TX receives its own trace and an incrementing sequence number. In
  ERROR-PASSIVE, TEC can remain at 128 while each attempt reports `rc=-4`;
  the trace must not freeze and subsequent attempts must not fail with `-2`.
- A full RX ring must not crash the probe. Cable disconnect alone is not a
  valid bus-off acceptance test; ERROR-PASSIVE is the expected stage-6 result.

#### SOFTWARE VERIFICATION (22:30 follow-up)

- `make -C firmware test BUILD=build-tx`: all three host suites report
  `ALL PASS`, including BUS with `IR=0xA4`, TCS=0 and ten polls producing
  CMR.AT, while OK and NOT_CONFIRMED remain without an additional abort.
- Probe mock tests report `ALL PASS` for a 217-B reply, one side-effect-free
  retry, second overflow, drain overflow and drain bound, no command reissue
  for RX/DIAG/config/TX ops, invalid reply length, full or incomplete replies
  returned as `None`, and desync recovery by draining before the next command.
  No case performs a zero-size read or passes invalid data to a parser.
- `make -C firmware probe-build BUILD=build-tx`: successful with
  arm-none-eabi-gcc 14.2.1. Image: 55856 B, MD5
  `e210ac569c3816d8e12e23876bfdc15a`, identity remains
  `openfw cancase-openfw v0.9` by the explicit repair exception above.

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

## Op 0x24 error counter reset (FW v0.10)

### Motivation and scope

RXERR=129 can persist across driver reloads because the external SJA1000 and
its counters survive while the firmware remains loaded. AN97076 section
5.2.1 permits TEC/REC writes only in Reset Mode. Op 0x22 also clears the
counters, but performs a full channel re-initialization. Before FW v0.11 this
carried the re-init wedge risk documented above; v0.11 adds the teardown and
error-safe exits. Op 0x24 remains the smaller diagnostic tool for a counter-
only reset without engine restart.

`can_clear_error_counters()` rejects OFF or invalid channels without SJA
access. Otherwise it enters RM with the proven 10 x 1 ms readback poll,
clears only TXERR and RXERR, and leaves RM with the proven 10 x 5 ms
readback poll. It does not touch BTR, ACR/AMR, IER, CDR, engine registers,
TX completion, or the CMR.AT gate. Success sets the RAM error state to
ACTIVE. The op takes exactly one channel byte and replies with one result
byte: 0 = ok, 1 = error, 2 = invalid channel/payload. Op 0x46/0x48 layouts
are unchanged, and the driver does not issue 0x24 after 0x22.

### Probe usage

```bash
python3 xlcan_probe.py --clear-counters --channel 0
```

The probe logs the op-0x24 result, reads op 0x46 for the same channel, and
requires both `txerr` and `rxerr` to be zero. The firmware identity is
`openfw cancase-openfw v0.10` (`v0.10-selftest` in the selftest variant).
The existing strict driver token parser already accepts v0.10, so no driver
source change was needed; bind-time dmesg verification remains a hardware
acceptance step.

### Software verification

- `make -C firmware test BUILD=build-err-reset`: all three host suites report
  `ALL PASS`, including counter clear, RM refusal without non-MOD writes, and
  the OFF gate without register access.
- `make -C firmware probe-build BUILD=build-err-reset`: successful with
  arm-none-eabi-gcc 14.2.1. Image: 56772 B, MD5
  `01a24fafbeb33dd9591edc08579a046c`, identity
  `openfw cancase-openfw v0.10`.
- A harness built from the unchanged driver parser function accepts v0.10 and
  v0.10-selftest, rejects v0.9.1, and passes the existing minimum-0.8 check.
