# Phase D verification record

## Verdict

- **Documentation, architecture, offline test and binary gates: PASS.**
- **Literal “every command really dry-run once” gate: NOT FULLY SATISFIED on
  this Linux host.** Windows/PowerShell commands and productive/hardware
  operations cannot be executed here. They are listed explicitly below; no
  Windows, productive-installation or hardware success is claimed.

An independent documentation review found seven issues; all were corrected
and the follow-up review reported no remaining blockers or contradictions.

## Required artifacts

- `README.md`
- `docs/firmware-architecture.md`
- `docs/usage-python-can.md`
- `docs/usage-xlcan.md`
- `docs/firmware-build.md`
- `kernel/xlcan/fw/cancase-openfw.bin`
- `kernel/xlcan/fw/cancase-openfw.bin.sha256`

The four required documents and README are English. Typographic dashes and
quotation marks are punctuation, not German prose.

## Executed checks

| Check | Result and evidence |
|---|---|
| Required files, Markdown fences and local links | PASS; custom local-link checker |
| Documentation code-block syntax | PASS; every Bash block with `bash -n`, Python RX/TX block with `py_compile` |
| Repo-root SHA-256 sidecar command | PASS; `kernel/xlcan/fw/cancase-openfw.bin: OK` |
| Repo-root MD5 and `cmp` | PASS; MD5 `a85793d985639ef1bd4e0265b54ea366` |
| Tracked BIN size and SHA-256 | PASS; 37,368 bytes; `dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63` |
| Toolchain and ELF ABI inspection | PASS; GCC 14.2.1 20241119, binutils 2.45.50…, ELF32 ARM EABI5 soft-float |
| Two final isolated clean release builds | PASS; `/tmp/cancase-phase-d-final-repro.ZWZCjj/build1` and `build2` |
| Cross-build and tracked-BIN `cmp` | PASS; all three BIN files byte-identical |
| ELF sizes | PASS; text 37,272 / data 96 / bss 925 bytes |
| Diagnostic symbol exclusion | PASS; symbol names only, no selftest/EP0/V4/C3/C5 match |
| Undefined-symbol and identity checks | PASS; no undefined symbols; release ident present, selftest ident absent |
| Python requirements/import | PASS; Python 3.14.4, python-can 4.6.1, PyUSB 1.2.1-2 |
| Temporary venv + pip `--dry-run` | PASS; `/tmp/cancase-phase-d-venv.nIeGpW`; resolver selected python-can 4.7.0 and PyUSB 1.3.1 without installing |
| `fwloader.py --help` | PASS; no device access |
| Standalone A1 imports | PASS after correcting the Phase-C hardware-script path |
| Python suites | **126/126 PASS**; log `/tmp/cancase-phase-d-python.log` |
| Firmware host suites | **3/3 ALL PASS** after private-header split |
| Firmware ASan+UBSan | **3/3 ALL PASS**; `/tmp/cancase-phase-d-asan-function.vFhdUl` |
| EP0 probe compile/link check | All objects compiled with the private header. Link stops at the known `.data`/`.text` overlap; the pre-Phase-D backup fails identically, so this is not a header regression. Release was rebuilt and matched the pin afterward. |
| Kernel `W=1` build and `make -n` | PASS; only compiler/pahole environment notices; logs `/tmp/cancase-phase-d-kernel-*.log` |
| `modprobe --dry-run --verbose can/xlcan` | Both returned 0; no module operation performed |
| APT install simulations | PASS for kernel prerequisites, DKMS and exact pinned ARM packages |
| udev example | PASS; `udevadm verify`: 1 success, 0 failures |
| Clean DKMS source archive | PASS; `--strip-components=2`; no MOK keys, `.o` or `.ko` files |
| `git diff --check` | PASS |

## Isolated DKMS execution

DKMS 3.2.2 provides `--dkmstree`, `--sourcetree` and `--installtree`, but no
`--dry-run` action. The following actions were really executed against
`/tmp/cancase-phase-d-dkms.HDEpwJ`:

- `dkms add`: PASS; source symlink created only in the temporary DKMS tree.
- `dkms build`: PASS; `xlcan.ko` built only in the temporary tree.
- `dkms install`: PASS after creating the temporary kernel directory. The
  command used `fakeroot` solely for DKMS's UID check, temporary install
  paths and `--no-depmod`. The module landed only at
  `/tmp/cancase-phase-d-dkms.HDEpwJ/install/7.0.0-48-generic/updates/dkms/xlcan.ko`.

Automatic signing reported `Permission denied` for the productive MOK path.
It was **not bypassed**. Productive `modules.dep` timestamps remained
`2026-12-22 09:21:03 +0100`. The productive DKMS listing is unchanged and
still contains the unrelated/pre-existing broken `xlcan/0.1` entry. Phase D
issued no real `modprobe` load command; the host currently reports an
`xlcan` module in `lsmod`, which was not used for any Phase-D test.

## Corrections produced by the dry-runs

- Ubuntu package corrected to `python3-usb`; `python3-pyusb` does not exist
  in the reference package index.
- DKMS archive extraction corrected to `--strip-components=2` and verified
  to exclude private keys and build products.
- Python installation moved into a virtual environment after the real pip
  dry-run exposed PEP 668 `externally managed environment`.
- SHA-256 sidecar now uses the repo-relative BIN path, matching the documented
  repo-root `sha256sum -c` command.
- Symbol checks read symbol names only and save `nm` output first, avoiding
  address false positives and hidden `nm` failures.
- `v020_config1.py` now imports `xlcan_probe` from its actual
  `kernel/xlcan/test/hardware` location without relying on test bootstrap
  path injection.

## Not executed / remaining validation

| Command class | Reason and required follow-up |
|---|---|
| PowerShell, Zadig, libusb DLL setup, `pnputil /enum-drivers`, `/export-driver`, `/delete-driver`, `/add-driver` | `pwsh` and `pnputil` are unavailable on this Linux host. Run in a disposable Windows 11 VM with a verified driver export; do not run deletion on a productive Windows installation. |
| Actual `Bus(...)` load/RX/TX, standalone `fwloader.py IMAGE`, oracle and power-cycle operations | No hardware was accessed. The Python snippet was compiled and 126 offline tests passed, but this is not hardware validation. |
| Productive `apt install`, `/usr/src` or `/lib/modules` installation, real `depmod`, real `modprobe`, `usermod`, udev reload | Protected productive system; simulations, temporary trees and read-only/dry-run forms were used instead. |
| `sudo apt update` | `apt-get -s update` is unsupported by this apt version, so no real update was performed. Package-install simulations passed independently. |
| `ip link set`, `candump`, `cansend` | Requires a controlled CAN setup and, for TX, a known partner/oracle. Not run. |
| Secure Boot enrollment/signing | Not performed and not bypassed. The isolated DKMS build exposed the expected key-permission limit. |

Therefore the documentation is ready for review, but the strict all-command
Gate D remains open only for the explicitly listed Windows, productive-system
and hardware validations.
