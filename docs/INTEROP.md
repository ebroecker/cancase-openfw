# Interoperability and legal context

## Why this project exists

The CANcase XL is a widely used CAN measurement and diagnostics
device. There is no vendor Linux support; without software like this
the device cannot be used under Linux at all. This project enables
interoperability between the device and free operating systems.

## What this repository contains — and what it does not

It contains exclusively **independent implementations**:

- Host software (`lib/`) — independently developed
- Firmware sources (`firmware/`) — independently developed
- Kernel module (`kernel/xlcan/`) — independently developed
- Protocol documentation (`docs/PROTOCOL.md`) — a description of
  functional facts (command codes, endpoints, data formats), which as
  such are not subject to copyright

**Not contained** and not distributed here:

- Manufacturer firmware components (boot code, vendor firmware)
- Code derived from vendor software, or disassemblies
- Vendor documentation

## Decompilation / protocol analysis

The protocol facts in `docs/PROTOCOL.md` were determined as part of an
analysis to establish interoperability between the user's own,
legitimately acquired device and Linux. Decompilation for the purpose
of achieving interoperability is permitted under European and German
law (Directive 2009/24/EC Art. 6, §69f UrhG) under conditions:
legitimate ownership of the device, interoperability as the goal, no
substantial reproduction of program code. All programs distributed
here are independent original works that merely use the documented
functional facts (the wire format).

The firmware of this project (`firmware/`) runs RAM-resident and
neither permanently replaces the factory firmware nor writes flash:
after unplugging, the device starts in its unmodified factory state.

## Not legal advice

This outline is a factual description of the project's basis, not
legal advice. When in doubt, consult a lawyer.
