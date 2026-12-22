#!/usr/bin/env python3
"""M2+M3 firmware patch v2: host-controlled bus-off + 0x46 TXERR/RXERR.

v2 fixes vs v1:
- candriver.c anchor adapted to the REAL formatting (3-line function,
  signature line only, no trailing-brace assumptions).
- the 0x46 transfer length is updated together with its header length
  (28 payload bytes, not only the header).
- idempotency reworked: every substitution carries a MARKER (the first
  added line); if the marker is present, the substitution is skipped.
  v1 could have appended the getter twice on a re-run.

Run from the REPO ROOT:    python3 apply_fw_m23.py
Asserted-once anchors, aborts WITHOUT writing on mismatch.
"""
import sys


def sub(path, old, new, changed):
    """Apply one substitution with marker-based idempotency."""
    if path not in changed:
        return
    src = changed[path]
    marker = next((ln for ln in new.split("\n") if ln and ln not in old), None)
    if marker and marker in src:
        print(f"UEBERSPRUNGEN (bereits gepatcht): {path}: {old[:48]!r}")
        return
    n = src.count(old)
    if n != 1:
        print(f"ABBRUCH: {path}: Anker {n}x gefunden (erwartet 1x): {old[:70]!r}")
        sys.exit(1)
    changed[path] = src.replace(old, new)


def main() -> int:
    changed = {}
    for p in ("firmware/include/cancase/candriver.h",
              "firmware/src/candriver.c",
              "firmware/src/main.c",
              "firmware/src/slcan_example.c"):
        try:
            with open(p, encoding="utf-8") as f:
                changed[p] = f.read()
        except OSError as e:
            print(f"ABBRUCH: {p} nicht lesbar: {e}")
            return 1

    # --- candriver.h: getter declaration -----------------------------------
    sub("firmware/include/cancase/candriver.h",
        "void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p);",
        "void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p);\n"
        "can_busoff_policy_t can_busoff_get_policy(can_channel_t ch);",
        changed)

    # --- candriver.c: getter definition (v2: signature-line anchor) ---------
    sub("firmware/src/candriver.c",
        "void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p) {",
        "can_busoff_policy_t can_busoff_get_policy(can_channel_t ch) "
        "{ return ctx[ch].busoff_policy; }\n\n"
        "void can_busoff_set_policy(can_channel_t ch, can_busoff_policy_t p) {",
        changed)

    # --- main.c: policy gate + ident bump -----------------------------------
    sub("firmware/src/main.c",
        "    if (st.state == CAN_ST_OPERATIONAL && (st.sr & 0x80))\n"
        "        can_busoff_recovery(CAN_CH0);",
        "    if (st.state == CAN_ST_OPERATIONAL && (st.sr & 0x80) &&\n"
        "        can_busoff_get_policy(CAN_CH0) == CAN_BUSOFF_AUTO)\n"
        "        can_busoff_recovery(CAN_CH0);",
        changed)
    sub("firmware/src/main.c",
        '"openfw cancase-openfw v0.2-selftest"',
        '"openfw cancase-openfw v0.3-selftest"',
        changed)
    sub("firmware/src/main.c",
        '"openfw cancase-openfw v0.2"',
        '"openfw cancase-openfw v0.3"',
        changed)

    # --- slcan_example.c: 0x22 policy + 0x46 counters ------------------------
    sub("firmware/src/slcan_example.c",
        "   op 0x22 config          -> a = bitrate, b = bit0 listen-only,",
        "   op 0x22 config          -> a = bitrate, b = bit0 listen-only,\n"
        " *                              bit1 busoff-policy (v0.3: 1 = AUTO\n"
        " *                              default, 0 = NOTIFY/host-controlled);",
        changed)
    sub("firmware/src/slcan_example.c",
        " *                              bit1 open; runs the full proven re-init",
        " *                              runs the full proven re-init",
        changed)
    sub("firmware/src/slcan_example.c",
        "/* config: a=bitrate, b=flags */",
        "/* config: a=bitrate, b=flags (bit1 = busoff-policy) */",
        changed)
    sub("firmware/src/slcan_example.c",
        "cfg.use_raw_btr = false; cfg.btr0 = cfg.btr1 = 0;",
        "cfg.use_raw_btr = false; cfg.btr0 = cfg.btr1 = 0;\n"
        "        /* v0.3 M2: b bit1 = busoff-policy. 1 = AUTO (FW-Default,\n"
        "         * abwaertskompatibel), 0 = NOTIFY (Host entscheidet per\n"
        "         * restart_ms / restart; Kernel-Treiber fordert 0 an). */",
        changed)
    sub("firmware/src/slcan_example.c",
        "r[16] = (can_init_channel(CAN_CH0, &cfg) == 0) ? 0u : 1u;",
        "r[16] = (can_init_channel(CAN_CH0, &cfg) == 0) ? 0u : 1u;\n"
        "        can_busoff_set_policy(CAN_CH0,\n"
        "                              (b & 2u) ? CAN_BUSOFF_AUTO\n"
        "                                       : CAN_BUSOFF_NOTIFY);",
        changed)
    sub("firmware/src/slcan_example.c",
        "Layout, 26 B payload:",
        "Layout, 28 B payload:",
        changed)
    sub("firmware/src/slcan_example.c",
        "         *  [25] selftest build flag (0/1) — for manifest-free identification",
        "         *  [25] selftest build flag (0/1)\n"
        "         *  [26] SJA TXERR  [27] SJA RXERR (v0.3, berr-counter for the host)",
        changed)
    sub("firmware/src/slcan_example.c",
        "uint8_t r7[16 + 26];",
        "uint8_t r7[16 + 28];   /* v0.3: +2 B TXERR/RXERR */",
        changed)
    sub("firmware/src/slcan_example.c",
        "usb_transport_reply_hdr(r7, op, 0u, 26u);",
        "r7[42] = (uint8_t)s.txerr;   /* v0.3 M3: SJA1000 */\n"
        "            r7[43] = (uint8_t)s.rxerr;\n"
        "            usb_transport_reply_hdr(r7, op, 0u, 28u);",
        changed)
    sub("firmware/src/slcan_example.c",
        "usb_transport_send(r7, 16u + 26u);",
        "usb_transport_send(r7, 16u + 28u);",
        changed)

    for p, src in changed.items():
        with open(p, "w", encoding="utf-8") as f:
            f.write(src)
        print(f"OK: {p} verarbeitet")
    print("\nM2+M3 angewendet. Naechste Schritte:")
    print("  make -C firmware test        # 0x46-Laengen-Asserts pruefen")
    print("  make -C firmware probe-build # Release-Build, Ident v0.3")
    print("  md5sum firmware/build/firmware.bin")
    return 0


if __name__ == "__main__":
    sys.exit(main())
