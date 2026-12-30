# python-can `cancase` backend on Linux and Windows

## Supported scope

The backend talks directly to openfw v0.21 through PyUSB; it does not use
`xlcan`. It implements classical CAN 2.0 RX/TX, software filters and the
OP21 Peek+ACK pump. CAN FD, custom timing, listen-only mode and
`receive_own_messages=True` are unsupported.

Linux Config-1 RX/TX and the scoped CH0 v0.21 acceptance are proven. The
Windows 11 Config-1 load/runtime chain was proven with the earlier v0.19b
image; **v0.21 itself has not been hardware-tested on Windows**.

## Prerequisites

- Python 3.10 or newer, including the `venv` module
- python-can 4.x
- PyUSB and a working libusb-1.0 backend
- Linux: permission to open the USB device (see the udev example below)
- Windows 11: **WinUSB** bound to the CANcase XL with Zadig, plus the
  libusb-1.0 DLL required by PyUSB

USB identity is **VID `0x1248`, PID `0x1001`**.

### Linux installation

Run from the repository root:

```bash
# Install python3-venv first if the venv module is unavailable.
mkdir -p "$HOME/.venvs"
python3 -m venv "$HOME/.venvs/cancase-openfw"
. "$HOME/.venvs/cancase-openfw/bin/activate"
python -m pip install 'python-can>=4,<5' pyusb
export PYTHONPATH="$PWD/lib/python${PYTHONPATH:+:$PYTHONPATH}"
export CANCASE_FW="$PWD/kernel/xlcan/fw/cancase-openfw.bin"
python -c 'import sys, can, usb; assert sys.version_info >= (3, 10); assert can.__version__.startswith("4."); print(sys.version.split()[0], can.__version__, usb.__version__)'
```

The virtual environment avoids PEP 668 "externally managed environment"
errors on current Linux distributions and keeps the repository unchanged.

Optional udev rule for a user in the `plugdev` group:

```udev
SUBSYSTEM=="usb", ATTR{idVendor}=="1248", ATTR{idProduct}=="1001", GROUP="plugdev", MODE="0660", ENV{ID_MM_DEVICE_IGNORE}="1"
```

Install it as `/etc/udev/rules.d/60-cancase-openfw.rules`, then reload udev
and replug the device:

```bash
sudo usermod -a -G plugdev "$USER"
sudo udevadm control --reload-rules
# Log out/in after changing group membership, then replug the CANcase XL.
```

This example rule was syntax-checked, not hardware-tested in Phase D. It
does not load a driver or call `set_configuration`. `ID_MM_DEVICE_IGNORE`
reduces ModemManager probing races.

### Windows 11 and reversible WinUSB binding

1. Install Python, then run in PowerShell from the repository root:

   ```powershell
   py -m venv "$env:USERPROFILE\.venvs\cancase-openfw"
   & "$env:USERPROFILE\.venvs\cancase-openfw\Scripts\Activate.ps1"
   python -m pip install 'python-can>=4,<5' pyusb
   $env:PYTHONPATH = "$PWD\lib\python;$env:PYTHONPATH"
   $env:CANCASE_FW = "$PWD\kernel\xlcan\fw\cancase-openfw.bin"
   python -c 'import sys, can, usb; assert sys.version_info >= (3, 10); assert can.__version__.startswith("4."); print(sys.version.split()[0], can.__version__, usb.__version__)'
   ```

   If PowerShell blocks `Activate.ps1`, use
   `$env:USERPROFILE\.venvs\cancase-openfw\Scripts\python.exe` directly in
   place of `python`.

2. Install the libusb-1.0 Windows backend so that PyUSB can load its DLL.
   This is separate from binding the device driver.
3. **Before changing the driver**, open Device Manager and verify
   `VID_1248&PID_1001` on the CANcase XL's **Details > Hardware IDs** page.
   Then open an elevated Terminal, use `pnputil /enum-drivers` to identify
   the currently installed original OEM INF, and export that exact package
   (replace `oemNN.inf`):

   ```powershell
   pnputil /enum-drivers
   pnputil /export-driver oemNN.inf "C:\DriverBackup\CANcaseXL"
   ```

   Verify that the exported INF, CAT and driver files exist. Without a
   verified export, stop here; a deletion alone is not a reversible backup.
4. Start Zadig as administrator. Enable **Options > List All Devices** and
   select the CANcase XL with VID `1248` and PID `1001`.
5. Select **WinUSB** and choose **Install Driver** or **Replace Driver**.
   Confirm the exact VID/PID before replacing anything.

Zadig/Windows installs the WinUSB binding as an OEM INF named `oemMM.inf`;
both `MM` and the original `NN` are machine-specific. Do not assume the
historical `oem52.inf` name. To reverse the change, uninstall the device in
Device Manager, then run an elevated Terminal with the **verified current
WinUSB INF** and the **exact exported original path**:

```powershell
pnputil /delete-driver oemMM.inf /uninstall
pnputil /add-driver "C:\DriverBackup\CANcaseXL\oemNN.inf" /install
pnputil /scan-devices
```

If the original device does not reappear, replug it or reboot. Do not delete
another OEM INF unless its current WinUSB identity and hardware IDs have
been reverified. Keep the original Vector driver installer as an additional
recovery option. Driver export/removal/restoration and Windows commands were
not executed on the Linux Phase-D host; they require a Windows dry-run/VM
check before productive use.

## Firmware load through `fwloader`

`cancase_interface.py` imports `fwloader` and calls its identity, download
and start primitives. With the default `auto_load=True`, `Bus(...)` performs
the complete load when it finds boot code. No separate loader command is
needed.

**Config-1 rule:** the backend requires active USB configuration 1 before
and after the load. It never calls `set_configuration()` and never detaches
a kernel driver. Do not issue `set_configuration(1)` or `set_configuration(2)`
after firmware start. If the active configuration is not 1, stop and power
cycle into boot code.

The standalone `lib/python/fwloader.py` CLI is a different, legacy
Config-2 workflow: it may unload/detach drivers and normalize to Config 2.
Do not use that CLI for the Config-1 python-can session.

The backend accepts only the pinned v0.21 image (MD5
`a85793d985639ef1bd4e0265b54ea366`) and identity
`openfw cancase-openfw v0.21`.

## RX/TX example

Start with a fresh power cycle, the CAN bus correctly terminated, and a
known partner or oracle for TX. Set `CANCASE_FW` as shown above, then run:

```python
import os
import can
import cancase_interface  # registers interface="cancase"

image = os.path.abspath(os.environ["CANCASE_FW"])

with can.Bus(
    interface="cancase",
    channel=0,
    bitrate=500000,
    image=image,
    auto_load=True,
    ignore_config=True,
) as bus:
    msg = bus.recv(timeout=1.0)
    if msg is not None:
        print(f"RX id=0x{msg.arbitration_id:X} data={msg.data.hex()}")

    # Send only with a known bus partner/oracle and safe bus load.
    bus.send(
        can.Message(
            arbitration_id=0x123,
            data=b"\xDE\xAD\xBE\xEF",
            dlc=4,
            is_extended_id=False,
        ),
        timeout=1.0,
    )
    print(bus.read_diag())
```

`ignore_config=True` is a python-can configuration option used by the
acceptance runner; it does not permit a USB `set_configuration` call.
OP23 `send()` confirms firmware parse acceptance, **not** a CAN bus
acknowledgement. Use `bus.read_diag()` for a current OP46 sample.
`bus.last_diag` is populated during normal shutdown and contains the final
sample after leaving the `with` block.

## Start and stop

- **Start:** power-cycle into boot code, then construct `Bus`. The backend
  loads if necessary, checks identity, and starts the selected channel with
  OP25.
- **Stop:** leaving the `with` block calls `shutdown()`, drains OP21 through
  a confirmed empty stage, reads OP46 and checks OP33 identity.
- Shutdown is a **host stop only**. The controller remains on-bus. Power
  cycle the CANcase XL before constructing a new session; there is no
  firmware stop op to invent.

See `phase-d-verification.md` for offline snippet checks and the limits of
platform/hardware dry-runs.
