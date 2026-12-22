#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Example 1: load an openfw image into the CANcase XL and start it.

The complete workflow in a few lines of library code: USB reset into
boot mode -> download -> start.

    sudo python3 load_and_start.py [firmware.bin]

Default image: ../../firmware/build/firmware.bin (standard openfw build).
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
import fwloader  # noqa: E402

IMAGE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(__file__), "..", "..", "firmware", "build", "firmware.bin")


def main():
    if not os.path.isfile(IMAGE):
        sys.exit(f"image not found: {IMAGE}\n"
                 "(build firmware/ first, or pass a path as argument)")
    with open(IMAGE, "rb") as f:
        image = f.read()
    print(f"loading {IMAGE} ({len(image)} B)")
    if not fwloader.boot_cycle(image):
        sys.exit("boot_cycle failed")
    print("firmware started (RAM). Replug restores the factory state.")


if __name__ == "__main__":
    main()
