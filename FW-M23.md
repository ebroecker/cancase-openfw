# M2+M3 firmware patch: host-controlled bus-off + 0x46 TXERR/RXERR

Pairs with kernel driver xlcan v0.2.

## Apply

From the repository root, with a clean tree:

```bash
git status
python3 apply_fw_m23.py
```

The script uses asserted-once anchors, is idempotent, and aborts without
writing when an anchor does not match. It updates both the op-0x46 reply
header length and the actual transfer length to 28 payload bytes.

## What it changes

1. **Bus-off policy is wired up (M2).** The firmware already had
   `can_busoff_policy_t` (`CAN_BUSOFF_AUTO`/`CAN_BUSOFF_NOTIFY`) and
   `can_busoff_set_policy()`, but nothing used the policy:
   - new getter `can_busoff_get_policy()` in `candriver.h/.c`;
   - `task_can_health()` auto-recovers only when the policy is AUTO;
   - op 0x22 flags bit 1 sets the policy: `1` selects AUTO (the
     firmware default and backward-compatible behavior), while `0`
     selects NOTIFY (the host controls recovery through `restart-ms`
     or `restart`). xlcan v0.2 requests NOTIFY. Bit 1 was an unused
     placeholder before this patch.
2. **Op 0x46 payload grows from 26 to 28 bytes (M3):** `[26]` is the
   SJA1000 TXERR and `[27]` is RXERR, filled by the existing
   `can_get_status()` for `IFLA_CAN_BERR_COUNTER` and state mapping in
   the driver. The driver length-gates the fields, so old firmware and
   new tools remain compatible.
3. The firmware identity is now `openfw cancase-openfw v0.3` (the
   selftest variant uses the `-selftest` suffix). The driver's identity
   gate still matches the `openfw cancase-openfw` prefix.

## Build and verify (software only)

```bash
make -C firmware test
make -C firmware probe-build
md5sum firmware/build/firmware.bin
cp firmware/build/firmware.bin kernel/xlcan/fw/cancase-openfw.bin
```

The resulting release image is 51340 bytes with MD5
`c4d60492283edf2a3fb060497cbec36d`. The host test suite passes and the
image contains the v0.3 identity. Hardware flashing and bus-off/restart
validation are deliberately not part of this software-only update.

## Compatibility

Firmware v0.2 ignores op-0x22 flags bit 1 and retains its AUTO policy,
so automatic recovery continues to work with xlcan v0.2. The driver
accepts both 26-byte v0.2 and 28-byte v0.3 op-0x46 replies; TXERR/RXERR
are read only when the additional two bytes are present.
