#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CANcase XL — host-side firmware loader.

Loads a custom RAM firmware image into the device's boot code and
starts it. Userspace alternative to a kernel driver's auto-loader.

Boot protocol (see docs/PROTOKOLL.md):
  1. device in boot code, USB config 1 (2 bulk EPs: 0x01 OUT / 0x81 IN)
  2. op 0x33 identity query — boot code answers "bootcode:"
  3. op 0x41 identity/init handshake (60 B zeros payload), 60 B reply
  4. op 0x40 download packets (<=1265 B data): {u16 0x40, u16 final, u16 0,
     u32 ram_addr (0x15000+off), u32 len, data..., 0x00}
  5. vendor control request (bRequest=1, wValue=1) = firmware start
  6. the started firmware re-initialises its USB side; a SET_CONFIGURATION
     resets host data toggles while the device keeps its own, so the first
     exchange afterwards can be lost — the driver retries queries up to 4x.

The loaded image is RAM-only: unplugging the device restores the original
state. Nothing here writes flash.

Usage (device must be in BOOT mode, i.e. freshly plugged and no kernel
driver bound to it):
  sudo python3 fwloader.py myfw.bin
  sudo python3 fwloader.py --requery       # after a start: query 0x33 4x
"""
import argparse
import struct
import sys
import time
import usb.core
import usb.util

VID, PID = 0x1248, 0x1001
EP_OUT, EP_IN = 0x01, 0x81
RAM_BASE = 0x15000
CHUNK = 1265


def open_device():
    import time as _t
    last = None
    # v0.43: patient — ModemManager probes vendor-specific devices right
    # after (re-)enumeration and holds the interface for several seconds;
    # the old 4 x 0.25 s window lost that race -> spurious EBUSY.
    for attempt in range(40):
        dev = usb.core.find(idVendor=VID, idProduct=PID)
        if dev is None:
            raise RuntimeError("CANcase XL not found — plug it in (boot mode: "
                               "module must not auto-load).")
        try:
            if dev.is_kernel_driver_active(0):
                dev.detach_kernel_driver(0)
        except usb.core.USBError as e:
            last = e
            _t.sleep(0.5)
            continue
        try:
            # ONLY reconfigure when needed: SET_CONFIGURATION on an already
            # configured device (boot code sits in config 2) kills it —
            # this unconditional call wedged boot-mode devices repeatedly.
            cfg = dev.get_active_configuration()
            if cfg.bConfigurationValue != 2:
                dev.set_configuration(2)
        except usb.core.USBError as e:
            # "busy" / "entity not found" races right after re-enumeration
            last = e
            _t.sleep(0.5)
            continue
        cfg = dev.get_active_configuration()
        intf = cfg.interfaces()[0]
        try:
            usb.util.claim_interface(dev, intf)
            return dev, cfg.bConfigurationValue
        except usb.core.USBError as e:
            # raise, not sys.exit: callers (boot_cycle retry loop) must be
            # able to catch and retry — SystemExit bypasses except Exception.
            last = e
            _t.sleep(0.5)
    raise RuntimeError(f"could not claim interface: {last} — is the "
                       f"xlcan module loaded? `sudo modprobe -r xlcan` "
                       f"and replug.")


def drain(dev):
    total = 0
    while True:
        try:
            total += len(dev.read(EP_IN, 512, timeout=250))
        except usb.core.USBError:
            break
    return total


def boot_cmd(dev, buf, expected, resend=True):
    """One boot-code command/reply exchange. Returns the reply bytes.

    The boot code can drop one packet per direction after a toggle parity
    mismatch (see the kernel driver's README). Sending a command again is
    safe: the boot code writes the same data to the same RAM address and
    just answers twice."""
    for attempt in range(4):
        dev.write(EP_OUT, buf, timeout=2000)
        rep = bytearray()
        try:
            for _ in range(2):
                rep += bytes(dev.read(EP_IN, max(512, expected), timeout=2000))
                if len(rep) >= expected:
                    return bytes(rep[:expected])
        except usb.core.USBError:
            if not resend:
                raise
            print(f"  retry {attempt + 1} for op 0x{buf[0]:02x} (reply lost)")
            # a late answer must not pass for the answer to the next
            # command: drain whatever arrives within a short window
            drain(dev)
    raise IOError(f"no reply to op 0x{buf[0]:02x}: {bytes(rep[:32]).hex()}")


def query_identity(dev):
    cmd = struct.pack('<HH', 0x33, 0)   # op + channel, as setup_cmd does
    for attempt in range(4):
        dev.write(EP_OUT, cmd, timeout=2000)
        try:
            rep = bytes(dev.read(EP_IN, 512, timeout=1500))
        except usb.core.USBError:
            print(f"0x33 query {attempt + 1}: no answer, retry")
            continue
        print(f"0x33 reply ({len(rep)} B): {rep[:32].hex()}")
        if len(rep) >= 13 and rep[4:13] == b"bootcode:":
            print("  -> boot code answers (device is in boot mode) ✓")
            return 'boot'
        print("  -> not the boot code; firmware already running?")
        return 'firmware'
    return 'silent'


def identity_41(dev):
    buf = bytearray(60)
    buf[0] = 0x41
    rep = boot_cmd(dev, bytes(buf), 60)
    print(f"0x41 identity reply: {rep.hex()}")
    return rep


def download(dev, image):
    """Download an image in driver-shaped packets: the boot code has never
    seen single-USB-packet 0x40 commands (the kernel driver's smallest is
    518 B = two bulk packets), so pad every command's data field up to
    CHUNK bytes. Padding lands in free RAM above the image — harmless.

    Empirical finding (2026-12-13): the boot code STARTS the image as soon
    as it consumes a chunk with the final flag set — the reply to that chunk
    is never sent (USB is already being handed over). A reply loss on the
    FINAL chunk therefore means success, not failure."""
    offs = list(range(0, len(image), CHUNK))
    for i, off in enumerate(offs):
        data = image[off:off + CHUNK]
        final = (i == len(offs) - 1)
        data = data.ljust(CHUNK, b'\0')
        pkt = struct.pack('<HHHII', 0x40, final, 0, RAM_BASE + off, CHUNK) + data + b'\0'
        if final:
            dev.write(EP_OUT, pkt, timeout=2000)
            try:
                rep = bytes(dev.read(EP_IN, 512, timeout=500))
                if rep[:2] == struct.pack('<H', 0x40 | 0x80) and rep[2:4] == b'\0\0':
                    print("final chunk acknowledged (boot code did not auto-start)")
                else:
                    print(f"final chunk: unexpected reply {rep[:8].hex()} — ignoring")
            except usb.core.USBError:
                print("final chunk consumed without reply — boot code started the image")
            return
        rep = boot_cmd(dev, pkt, 6)
        if rep[:2] != struct.pack('<H', 0x40 | 0x80) or rep[2:4] != b'\0\0':
            raise IOError(f"download refused at offset 0x{off:x}: {rep.hex()}")
    print(f"downloaded {len(image)} bytes (padded to full chunks) to RAM @0x{RAM_BASE:x}")


def start(dev):
    # bRequest=1, wValue=1, vendor OUT to device
    # Final-Chunk-Auto-Start: nach erfolgreichem Download startet der
    # Bootcode das Image von selbst; das Start-Kommando laeuft dann ins
    # Leere (USB gone ist normal) — kein Traceback, klare Notiz.
    try:
        dev.ctrl_transfer(0x40, 1, 1, 0, b'', timeout=2000)
        print("firmware start request sent")
    except usb.core.USBError as e:
        print("start request timeout after auto-start (%s) — normal, "
              "image laeuft" % e)
    time.sleep(0.2)


def requery(dev):
    drain(dev)
    for attempt in range(4):
        try:
            cmd = struct.pack('<HH', 0x33, 0)
            dev.write(EP_OUT, cmd, timeout=2000)
            rep = bytes(dev.read(EP_IN, 512, timeout=1500))
            print(f"0x33 re-query {attempt + 1}: {rep[:64].hex()}")
            return rep
        except usb.core.USBError:
            print(f"0x33 re-query {attempt + 1}: timeout")
    return None


def usb_reset(dev):
    """USBDEVFS_RESET: the device re-enumerates back in BOOT mode (per the
    kernel driver's README) — no physical replug needed.
    v1.03: ENODEV-tolerant — a stale node (device re-enumerated meanwhile)
    raises OSError(19) here and used to kill the whole boot_cycle with it.
    On ENODEV: re-find the device and retry once on the fresh node."""
    import fcntl, os
    for attempt in range(3):
        path = f"/dev/bus/usb/{dev.bus:03d}/{dev.address:03d}"
        try:
            fd = os.open(path, os.O_WRONLY)
        except OSError:
            d2 = usb.core.find(idVendor=VID, idProduct=PID)
            if d2 is None:
                print(f"usb_reset: device gone (attempt {attempt + 1})")
                time.sleep(1.0)
                continue
            dev = d2
            continue
        try:
            fcntl.ioctl(fd, 21780)  # USBDEVFS_RESET = _IO(0x55, 20)
            os.close(fd)
        except OSError as e:
            os.close(fd)
            print(f"usb_reset: ioctl failed ({e}) — re-finding device")
            time.sleep(1.0)
            d2 = usb.core.find(idVendor=VID, idProduct=PID)
            if d2 is None:
                continue
            dev = d2
            continue
        print(f"USB reset on {path}: device re-enumerates in boot mode")
        return


def alive_reload(dev, image):
    """v0.26 fast path: if OUR firmware is alive, reload it natively via
    op 0x40 (staged at 0x30000, started by a PIC stub) — no USB reset,
    no replug, no wedge. Returns True if the new fw answers afterwards."""
    drain(dev)
    rep = b''
    for _q in range(6):
        try:
            dev.write(EP_OUT, struct.pack('<HH', 0x33, 0), timeout=2000)
            rep = bytes(dev.read(EP_IN, 512, timeout=1500))
            # das Reply kann im verzoegerten Format kommen (aa/b3 auf
            # Offset 2) — Inhalt zaehlt, nicht die Position
            if b'vibe-openfw' in rep:
                break
        except usb.core.USBError:
            pass
        drain(dev)
        time.sleep(0.2)
    if b'vibe-openfw' not in rep:
        return False
    print("our fw is alive — native reload via op 0x40 (no USB reset)")
    with open(image, 'rb') as f:
        img = f.read()
    download(dev, img)          # final chunk: fw copies + starts itself
    time.sleep(0.5)
    drain(dev)
    for attempt in range(6):
        try:
            dev.write(EP_OUT, struct.pack('<HH', 0x33, 0), timeout=2000)
            rep = bytes(dev.read(EP_IN, 512, timeout=1500))
            print(f"new fw answers 0x33: {rep[:64]}")
            if b'vibe-openfw' in rep:
                return True
        except usb.core.USBError:
            pass
        drain(dev)
        time.sleep(0.3)
    print("reload sent but new fw does not answer — device may be wedged,")
    print("REPLUG needed (no USB reset attempted to avoid further damage)")
    raise SystemExit(1)


def boot_cycle(image):
    """One attempt: rmmod, USB reset into boot mode, win the claim race,
    verify boot code, download and start. Returns True on success."""
    import subprocess, time
    subprocess.run(["modprobe", "-r", "xlcan"], check=False)
    # find + claim now (works whether boot or runtime code answers)
    dev, cfg = open_device()
    # v0.43: native reload (op 0x40 stub) is opt-in ONLY — the stub start
    # reliably kills the USB ("USB stirbt beim Stub-Start", v0.26 note) and
    # each occurrence costs a physical replug. Default: soft 0x66 reboot
    # into boot code (reliable) / USB reset.
    if '--native' in sys.argv:
        # v0.26 fast path: our fw alive -> native reload, no reset needed.
        # ONLY for our own image: the op-0x40 stub start wedges when staging
        # the vendor firmware (it is not our image and the path is broken).
        try:
            with open(image, 'rb') as _f:
                _is_ours = b'vibe-openfw' in _f.read()
            if _is_ours and alive_reload(dev, image):
                return True
        except SystemExit:
            raise
        except Exception as e:
            print(f"alive-reload path failed ({e}), falling back to reset")
    print(f"claimed (config {cfg}); entering boot mode ...")
    # v0.34: soft reboot first (op 0x10 memtype 0x66). Only OUR fw knows
    # it; the vendor fw refuses it harmlessly. This avoids the USB reset
    # wedge when our fw is the one running.
    try:
        dev.write(0x01, struct.pack('<HHIII', 0x10, 0, 0x66, 0, 0), timeout=800)
        time.sleep(1.0)
    except Exception:
        pass
    usb.util.dispose_resources(dev)
    soft = None
    deadline = time.time() + 15.0
    while time.time() < deadline:
        subprocess.run(["modprobe", "-r", "xlcan"], check=False)
        try:
            d2, _c = open_device()
            try:
                if query_identity(d2) == 'boot':
                    soft = d2
                    print("soft reboot into boot code OK")
                    break
            except Exception:
                pass
            usb.util.dispose_resources(d2)
        except Exception:
            pass
        time.sleep(0.3)
    if soft is not None:
        dev, cfg = soft, 2
    else:
        # the buffered 0x66 may have rebooted the device meanwhile —
        # RE-FIND it first; resetting the stale node kills the run
        try:
            usb.util.dispose_resources(dev)
        except Exception:
            pass
        dev2 = None
        for _ in range(10):
            d3 = usb.core.find(idVendor=VID, idProduct=PID)
            if d3 is None:
                time.sleep(1)
                continue
            try:
                dev2, cfg2 = open_device()
                break
            except Exception:
                time.sleep(0.5)
        if dev2 is not None:
            # v0.61e: a fresh node's first identity query can time out —
            # never conclude "not boot" from one sample (usb_reset on a
            # boot-mode device kills it off the bus, replug required).
            is_boot = False
            for _q in range(6):
                try:
                    if query_identity(dev2) == 'boot':
                        is_boot = True
                        break
                except Exception:
                    pass
                time.sleep(1.0)
            if is_boot:
                print("device back in boot mode (buffered 0x66)")
                dev, cfg = dev2, 2
                dev = None   # handled below
            else:
                # v0.62: firmware is answering (ours or vendor). If the image
                # is ours, prefer the native op-0x40 reload — no USB reset,
                # no replug, no wedge. For vendor images try the DIRECT
                # 0x40-chunk download on the running firmware (v0.60-proven).
                # usb_reset stays the LAST resort (empirically kills the
                # device off the bus).
                try:
                    with open(image, 'rb') as _f:
                        _is_ours = b'vibe-openfw' in _f.read()
                except Exception:
                    _is_ours = False
                if _is_ours:
                    try:
                        if alive_reload(dev2, image):
                            return True
                        print("alive-reload returned False")
                    except Exception as e:
                        print(f"alive-reload failed ({e})")
                else:
                    try:
                        with open(image, 'rb') as f:
                            img = f.read()
                        print("direct download to running firmware (no reset)")
                        drain(dev2)
                        download(dev2, img)
                        try:
                            start(dev2)
                            rep = requery(dev2)
                        except usb.core.USBError as e:
                            print(f"start/requery: {e}")
                            rep = None
                        if rep is None:
                            print("no 0x33 answer: image alive (silent)")
                            return True
                        if rep[4:13] != b"bootcode:":
                            print(f"image answered 0x33: {rep[:48].hex()}")
                            return True
                        print("bootcode answered after start — image crashed")
                    except (usb.core.USBError, IOError) as e:
                        print(f"direct download failed: {e} — fallback reset")
                print("soft reboot no-op; USB reset into boot mode ...")
                usb_reset(dev2)
                dev = None
        else:
            print("soft reboot no-op; USB reset into boot mode ...")
            dev, cfg = open_device()
            usb_reset(dev)
        dev = None
    # tight re-claim loop after a USB reset: udev races us with modprobe;
    # whoever holds the claim wins. Try immediately and keep trying for ~3 s.
    if dev is None:
        dev = None
        deadline = time.time() + 15.0
        while time.time() < deadline:
            subprocess.run(["modprobe", "-r", "xlcan"], check=False)
            try:
                dev, cfg = open_device()
                break
            except SystemExit:
                raise
            except Exception:
                time.sleep(0.05)
        if dev is None:
            print("could not re-claim after reset")
            return False
    drain(dev)
    state = query_identity(dev)
    if state != 'boot':
        print("kernel module won the race (firmware already running)")
        return False
    identity_41(dev)
    with open(image, 'rb') as f:
        img = f.read()
    try:
        download(dev, img)
    except (usb.core.USBError, IOError) as e:
        print(f"download failed: {e}")
        print("device is likely wedged (bulk dead): unplug and replug it,")
        print("then retry — a fresh boot code is needed.")
        usb.util.dispose_resources(dev)
        return False
    try:
        start(dev)
        rep = requery(dev)
    except usb.core.USBError as e:
        print(f"start/requery: {e} (USB gone is normal after our start)")
        rep = None
    if rep is None:
        print("no 0x33 answer: our idle image is alive (it does not serve USB)")
    elif rep[4:13] == b"bootcode:":
        print("BOOTCODE answered after start: our image crashed or a watchdog reset it")
    else:
        print(f"our firmware answered 0x33: {rep[:64].hex()}")
    return True


def main():
    import subprocess
    ap = argparse.ArgumentParser()
    ap.add_argument('image', nargs='?', help='firmware binary to load (raw image, linked at 0x15000)')
    ap.add_argument('--requery', action='store_true', help='only query 0x33 after a start')
    ap.add_argument('--usbreset', action='store_true',
                    help='reset the device into boot mode (no replug needed)')
    ap.add_argument('--restore', action='store_true',
                    help='reload the kernel module so the device returns to normal CAN duty')
    ap.add_argument('--bootload', metavar='IMAGE',
                    help='full workflow: reset to boot mode, download IMAGE, start it')
    args = ap.parse_args()

    if args.restore:
        subprocess.run(["modprobe", "xlcan"], check=False)
        print("xlcan module loaded; interfaces come back DOWN (ip link set ... up)")
        return

    if args.bootload:
        for attempt in range(3):
            print(f"=== bootload attempt {attempt + 1}")
            try:
                if boot_cycle(args.bootload):
                    return
            except RuntimeError as e:
                print(f"attempt failed: {e}")
            time.sleep(1.5)
        sys.exit("bootload failed after 3 attempts")

    # plain load path: device must ALREADY be in boot mode
    subprocess.run(["modprobe", "-r", "xlcan"], check=False)
    dev, cfg = open_device()
    print(f"active config {cfg}")
    st = drain(dev)
    if st:
        print(f"drained {st} stale bytes")

    if args.requery:
        requery(dev)
        return
    if args.usbreset:
        usb_reset(dev)
        time.sleep(1.0)
        subprocess.run(["modprobe", "-r", "xlcan"], check=False)
        print("device reset to boot mode; module removed")
        return
    if not args.image:
        sys.exit("nothing to do: give an image, --bootload, --requery or --restore")

    state = query_identity(dev)
    if state != 'boot':
        sys.exit("refusing to download into a running firmware — use --bootload.")
    identity_41(dev)
    with open(args.image, 'rb') as f:
        image = f.read()
    download(dev, image)
    start(dev)
    print("started. If the image implements the runtime 0x33 query, verify with --requery.")


if __name__ == '__main__':
    main()
