# Phase E — release file list and commit plan

## Status and method

- Source inventory: `docs/release-inventory.md`, copied unchanged from the Phase-A checkpoint in the main checkout.
- Inventory SHA-256: `d4b6901d783d899fe495b3e9d27764d5d2e4929d07d28f6b62e327c1d09de470`.
- Release branch: `feat/fw-v0.21-release-cleanup`; base `f75d25d`.
- Every changed/untracked path is assigned exactly once below. Status `A` = add, `D` = delete, `M` = modify. Git may report add/delete pairs as renames.
- The pinned `kernel/xlcan/fw/cancase-openfw.bin` was already tracked at the base and is unchanged. It remains in the release snapshot; only its new SHA-256 sidecar is added.
- No commit or main merge is created by this plan. Verification uses a temporary index; the real index remains untouched.

## Commit series

### 1. `refactor(fw): clean release sources and private headers`

| Status | File |
|---|---|
| `M` | `firmware/Makefile` |
| `M` | `firmware/include/cancase/board_hal.h` |
| `M` | `firmware/include/cancase/candriver.h` |
| `D` | `firmware/include/cancase/candriver_internal.h` |
| `M` | `firmware/include/cancase/diag_legacy.h` |
| `D` | `firmware/include/cancase/ep0_probe.h` |
| `M` | `firmware/include/cancase/led.h` |
| `M` | `firmware/include/cancase/op_dispatch.h` |
| `M` | `firmware/include/cancase/usb_backend.h` |
| `M` | `firmware/include/cancase/usb_transport.h` |
| `A` | `firmware/include/cancase/selftest.h` |
| `M` | `firmware/linker/nor_flash.ld` |
| `M` | `firmware/src/board_hal.c` |
| `M` | `firmware/src/candriver_core.c` |
| `M` | `firmware/src/candriver_status.c` |
| `M` | `firmware/src/candriver_tx.c` |
| `A` | `firmware/src/candriver_internal.h` |
| `M` | `firmware/src/diag_legacy.c` |
| `M` | `firmware/src/ep0_probe.c` |
| `M` | `firmware/src/led.c` |
| `A` | `firmware/src/led_internal.h` |
| `M` | `firmware/src/main.c` |
| `M` | `firmware/src/op_dispatch.c` |
| `A` | `firmware/src/op_dispatch_internal.h` |
| `A` | `firmware/src/selftest.c` |
| `M` | `firmware/src/usb_transport.c` |
| `M` | `firmware/test/hal_stubs.c` |
| `M` | `firmware/test/test_candriver.c` |
| `M` | `firmware/test/test_replylimit.c` |
| `M` | `firmware/test/test_slcan.c` |
| `M` | `firmware/test/test_usb_transport.c` |
| `M` | `firmware/test/usb_transport_host.c` |
| `M` | `firmware/test/usb_transport_host.h` |

### 2. `refactor(host): clean production Python and xlcan sources`

| Status | File |
|---|---|
| `D` | `FW-M23.md` |
| `D` | `apply_fw_m23.py` |
| `M` | `kernel/xlcan/Makefile` |
| `M` | `kernel/xlcan/dkms.conf` |
| `M` | `kernel/xlcan/sign-module.sh` |
| `M` | `kernel/xlcan/xlcan.c` |
| `M` | `lib/python/fwloader.py` |
| `M` | `lib/python/v020_peek_ack.py` |

### 3. `refactor(test): separate production diagnostic and hardware suites`

| Status | File |
|---|---|
| `A` | `docs/v0.21-phase-c-report.md` |
| `M` | `kernel/xlcan/README.md` |
| `D` | `kernel/xlcan/test/test_xlcan_v020_probe.py` |
| `D` | `kernel/xlcan/test/xlcan_abnahme_ch0.sh` |
| `D` | `kernel/xlcan/test/xlcan_idle_flood.py` |
| `D` | `kernel/xlcan/test/xlcan_oracle.py` |
| `D` | `kernel/xlcan/test/xlcan_probe.py` |
| `D` | `kernel/xlcan/test/xlcan_smoketest.sh` |
| `A` | `kernel/xlcan/test/hardware/__init__.py` |
| `A` | `kernel/xlcan/test/hardware/xlcan_abnahme_ch0.sh` |
| `A` | `kernel/xlcan/test/hardware/xlcan_idle_flood.py` |
| `A` | `kernel/xlcan/test/hardware/xlcan_oracle.py` |
| `A` | `kernel/xlcan/test/hardware/xlcan_probe.py` |
| `A` | `kernel/xlcan/test/hardware/xlcan_smoketest.sh` |
| `D` | `lib/python/test_cancase_interface.py` |
| `D` | `lib/python/test_v019c_hardware.py` |
| `D` | `lib/python/test_v019c_hardware_attempt2.py` |
| `D` | `lib/python/test_v019c_soak.py` |
| `D` | `lib/python/test_v020_config1.py` |
| `D` | `lib/python/test_v020_linux_soak.py` |
| `D` | `lib/python/test_v020_peek_ack.py` |
| `D` | `lib/python/test_v021_hardware.py` |
| `D` | `lib/python/v019c_hardware.py` |
| `D` | `lib/python/v019c_hardware_attempt2.py` |
| `D` | `lib/python/v019c_soak.py` |
| `M` | `lib/python/v020_config1.py` |
| `M` | `lib/python/v020_linux_soak.py` |
| `M` | `lib/python/v021_hardware.py` |
| `A` | `tests/__init__.py` |
| `A` | `tests/diagnostic/__init__.py` |
| `A` | `tests/diagnostic/test_xlcan_v020_probe.py` |
| `A` | `tests/hardware/__init__.py` |
| `A` | `tests/hardware/test_v020_config1.py` |
| `A` | `tests/hardware/test_v020_linux_soak.py` |
| `A` | `tests/hardware/test_v021_hardware.py` |
| `A` | `tests/production/__init__.py` |
| `A` | `tests/production/test_cancase_interface.py` |
| `A` | `tests/production/test_v020_peek_ack.py` |

### 4. `docs(fw): add architecture and reproducible build guide`

| Status | File |
|---|---|
| `A` | `docs/firmware-architecture.md` |
| `A` | `docs/firmware-build.md` |
| `A` | `docs/phase-d-verification.md` |

### 5. `docs: add host usage guides and firmware checksum`

| Status | File |
|---|---|
| `M` | `README.md` |
| `A` | `docs/usage-python-can.md` |
| `A` | `docs/usage-xlcan.md` |
| `A` | `kernel/xlcan/fw/cancase-openfw.bin.sha256` |

The existing pinned BIN is retained unchanged; no binary diff is introduced in this commit.

### 6. `chore(release): exclude artifacts and record commit inventory`

| Status | File |
|---|---|
| `M` | `.gitignore` |
| `A` | `docs/release-inventory.md` |
| `A` | `docs/phase-e-commit-plan.md` |

## Phase-A files explicitly excluded from the release snapshot

These 42 files are not staged, exported or intended for main. They remain local diagnostic/project-record material. Inclusion of `docs/release-inventory.md` documents the exclusion; it does not include the listed files.

- `docs/v0.21-err-led-all.md`
- `docs/v0.21-err-led-blink-caninit.md`
- `docs/v0.21-err-led-caninit.md`
- `docs/v0.21-err-led-probe.md`
- `docs/v0.21-err-led-static.md`
- `firmware/build.root-backup/board_hal.d`
- `firmware/build.root-backup/candriver_core.d`
- `firmware/build.root-backup/candriver_status.d`
- `firmware/build.root-backup/candriver_tx.d`
- `firmware/build.root-backup/diag_legacy.d`
- `firmware/build.root-backup/ep0_probe.d`
- `firmware/build.root-backup/firmware.map`
- `firmware/build.root-backup/led.d`
- `firmware/build.root-backup/main.d`
- `firmware/build.root-backup/op_dispatch.d`
- `firmware/build.root-backup/startup.d`
- `firmware/build.root-backup/usb_transport.d`
- `firmware/include/cancase/led_err_probe.h`
- `firmware/src/led_err_probe.c`
- `firmware/test/test_err_probe_dispatch.c`
- `firmware/test/test_led_err_all.c`
- `firmware/test/test_led_err_probe.c`
- `firmware/test/test_led_err_static.c`
- `fw-brief-v0.13st-stage-bisect.md`
- `fw-brief-v0.13wd-wdtest.md`
- `fw-brief-v0.14-op-0x25.md`
- `kernel/xlcan/test/xlcan_abnahme_ch0_v0.13.sh`
- `lib/python/test_v021_err_led_all.py`
- `lib/python/test_v021_err_led_blink_caninit.py`
- `lib/python/test_v021_err_led_caninit.py`
- `lib/python/test_v021_err_led_probe.py`
- `lib/python/test_v021_err_led_static.py`
- `lib/python/v021_err_led_all.py`
- `lib/python/v021_err_led_blink_caninit.py`
- `lib/python/v021_err_led_caninit.py`
- `lib/python/v021_err_led_probe.py`
- `lib/python/v021_err_led_static.py`
- `tberr2_1529.log`
- `tberr_test.sh`
- `tberr_test_v2.sh`
- `vibe.txt`
- `xlcan-brief-0.12-can-start.md`

## Shared files: include only the cleanup-branch version

The main checkout has separate uncommitted ERR-probe hunks in these five files. The release uses only the cleanup-branch versions, which contain no `CANCASE_ERR_LED_PROBE`/`led_err_probe` markers. Do not stage the main checkout wholesale and do not merge over these local hunks without preserving them separately.

| File | Release action |
|---|---|
| `firmware/Makefile` | Include cleanup-branch version; exclude main-checkout ERR-probe hunks |
| `firmware/include/cancase/op_dispatch.h` | Include cleanup-branch version; exclude main-checkout ERR-probe hunks |
| `firmware/linker/nor_flash.ld` | Include cleanup-branch version; exclude main-checkout ERR-probe hunks |
| `firmware/src/main.c` | Include cleanup-branch version; exclude main-checkout ERR-probe hunks |
| `firmware/src/op_dispatch.c` | Include cleanup-branch version; exclude main-checkout ERR-probe hunks |

## Artifact and index hygiene

- `.gitignore` now also covers `firmware/build.root-backup/` and root-level `*.log`/`*.csv`; existing build, artifact, Python-cache and signing-key exclusions remain.
- Excluded from the index: `artifacts/`, all build outputs, root backup data, logs/CSVs, Python caches, MOK/key material and every Phase-A exclusion above.
- The only BIN in the release index is the approved `kernel/xlcan/fw/cancase-openfw.bin`.
- The main checkout is dirty with the shared hunks and local files listed above. Never use `git add -A` there for this release.

## Gate E verification

| Check | Result |
|---|---|
| Real index unchanged | PASS; zero staged paths before and after temporary-index work |
| Temporary index | `/tmp/cancase-phase-e-index.sdMV5l/index` |
| Pre-plan index artifact/exclusion scan | PASS; 98 files, no artifacts and none of the 42 exclusions |
| ERR-probe marker scan in indexed firmware | PASS; no matches |
| Exported pre-plan snapshot | PASS; 98 files |
| Snapshot Python | **126/126 PASS**, plus standalone A1 imports, `py_compile` and `bash -n` |
| Snapshot firmware | **3/3 suites PASS**; clean release build and symbol checks PASS |
| Snapshot kernel | **`W=1` PASS**; only compiler/pahole/BTF environment notices |
| Snapshot BIN | MD5 `a85793d985639ef1bd4e0265b54ea366`; SHA-256 `dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63`; `cmp` PASS |
| ELF sizes | text 37,272 / data 96 / bss 925 bytes |
| Commit 1 test tree | Firmware suites, clean build and pin comparison PASS |
| Commit 2 test tree | Legacy suites **146+9 PASS** and kernel `W=1` PASS |
| Commit 3 test tree | Split suites **126/126 PASS** and standalone A1 imports PASS |
| Final index including this plan | 99 files; artifact scan, `git diff --cached --check`, exported-snapshot build and pin comparison repeated |
| Clean release export | `/tmp/cancase-phase-e-index.sdMV5l/snapshot-release`; exactly 99 files, without test-generated artifacts |

Pre-plan logs are under `/tmp/cancase-phase-e-index.sdMV5l` (`python-pre.log`, `fw-test-pre.log`, `fw-build-pre.log`, `kernel-pre.log`). `snapshot-pre`, `snapshot-final` and `series/` are test workspaces and may contain generated artifacts; they are not packaging exports. The clean packaging export is `snapshot-release`.

## Integration boundary

This plan prepares six reviewable commits but does not create them. A main merge requires a separate explicit approval and a clean strategy for the main checkout’s local ERR-probe files and shared hunks.
