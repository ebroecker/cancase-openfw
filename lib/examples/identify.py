#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Example 2: identify who is currently running in the CANcase XL.

Distinguishes the boot code (config 1, answers "bootcode:") from a
running firmware (config 2, op 0x33). Read-only and safe.

    sudo python3 identify.py
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
import fwloader  # noqa: E402


def main():
    dev, cfg = fwloader.open_device()
    print(f"found: USB config {cfg}")
    fwloader.drain(dev)
    state = fwloader.query_identity(dev)
    if state == "boot":
        print("state: BOOT CODE (RAM empty, ready to load)")
    elif state == "firmware":
        print("state: RUNTIME FIRMWARE (see the 0x33 reply above)")
    else:
        print("state: SILENT (no answer after 4 tries)")


if __name__ == "__main__":
    main()
