# Reproducible openfw firmware build

## Reference toolchain and ABI

Byte reproducibility was verified with this exact environment:

| Component | Required reference version |
|---|---|
| `gcc-arm-none-eabi` Ubuntu package | `15:14.2.rel1-1` (`amd64`) |
| `arm-none-eabi-gcc` | `14.2.1 20241119` |
| `binutils-arm-none-eabi` Ubuntu package | `2.45.50.20251209-1ubuntu1+23build1` (`amd64`) |
| `arm-none-eabi-objcopy` | `2.45.50.20251209-1ubuntu1+23build1` |
| Target CPU | ARM7TDMI, ARMv4T, ARM state |
| ELF | ELF32, little-endian, ARM, EABI version 5 |
| Floating-point ABI | soft-float (`EF_ARM_ABI_FLOAT_SOFT`) |
| Link address | raw image at `0x15000`; data VMA in the 12-KiB SRAM region at `0x24000` |

Check the tools:

```bash
arm-none-eabi-gcc --version
arm-none-eabi-objcopy --version
make --version
```

On the reference Ubuntu system the packages can be requested explicitly:

```bash
sudo apt install gcc-arm-none-eabi=15:14.2.rel1-1 binutils-arm-none-eabi=2.45.50.20251209-1ubuntu1+23build1
```

Another compiler/binutils version, different flags, stale objects or probe
flags can change the image. Use the versions above when comparing hashes.

## Normal release build

From the repository root:

```bash
make -C firmware clean
make -C firmware CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
md5sum firmware/build/firmware.bin
sha256sum firmware/build/firmware.bin
arm-none-eabi-size firmware/build/firmware.elf
```

Do not add `EP0_PROBE=1`, `CANCASE_EP0_PROBE`, V4/C3/C5 or other diagnostic
flags. Always clean when changing flags.

Expected release properties:

```text
Identity: openfw cancase-openfw v0.21
BIN size: 37368 bytes
MD5:      a85793d985639ef1bd4e0265b54ea366
SHA256:   dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63
ELF text: 37272 bytes
ELF data: 96 bytes
ELF bss:  925 bytes
```

Compare with the tracked binary:

```bash
cmp firmware/build/firmware.bin kernel/xlcan/fw/cancase-openfw.bin
sha256sum -c kernel/xlcan/fw/cancase-openfw.bin.sha256
```

## Two isolated builds

Run this block from the repository root. It builds two separate copies and
compares both with each other and with the tracked pin:

```bash
set -e
WORK=$(mktemp -d)
for N in 1 2; do
    mkdir -p "$WORK/build$N"
    cp -a firmware "$WORK/build$N/firmware"
    make -C "$WORK/build$N/firmware" clean
    make -C "$WORK/build$N/firmware" CFLAGS_EXTRA=-DCANCASE_NO_SELFTEST
done
cmp "$WORK/build1/firmware/build/firmware.bin" "$WORK/build2/firmware/build/firmware.bin"
cmp "$WORK/build1/firmware/build/firmware.bin" kernel/xlcan/fw/cancase-openfw.bin
cmp "$WORK/build2/firmware/build/firmware.bin" kernel/xlcan/fw/cancase-openfw.bin
md5sum "$WORK"/build*/firmware/build/firmware.bin
sha256sum "$WORK"/build*/firmware/build/firmware.bin
printf 'Isolated builds: %s\n' "$WORK"
```

## Symbol and identity exclusion checks

Run against either isolated ELF/BIN:

```bash
set -e
ELF="$WORK/build1/firmware/build/firmware.elf"
BIN="$WORK/build1/firmware/build/firmware.bin"

arm-none-eabi-nm --defined-only "$ELF" > "$WORK/firmware.nm"
if awk '{print $3}' "$WORK/firmware.nm" | grep -Ei 'selftest|ep0_probe|led_err_probe|v4_|c3_|c5_'; then
    echo 'Forbidden selftest/probe symbol found' >&2
    exit 1
fi
test -z "$(arm-none-eabi-nm -u "$ELF")"
strings "$BIN" | grep -Fx 'openfw cancase-openfw v0.21'
! strings "$BIN" | grep -F 'v0.21-selftest'
```

The `awk` step is important: grep only symbol names, not hexadecimal nm
addresses. `CANCASE_NO_SELFTEST` removes the cyclic selftest; the normal
source list also excludes `ep0_probe.c`. Legacy diagnostic ops are a separate
documented exception and are not claimed to be absent.

Run the host suites as an additional gate:

```bash
make -C firmware test
```

## What the ELF and BIN are

`firmware.elf` is an ELF32 ARM EABI5 soft-float file with symbols, sections,
virtual addresses and load addresses. `firmware.bin` is the raw `objcopy`
image produced from that ELF for the boot-code RAM downloader. The linker
script places the raw image at `0x15000` and data in the separate SRAM VMA
region; the BIN is not a generic ARM Linux executable.

**Do not flash the ELF or BIN manually.** Use only the Config-1
`Bus(..., auto_load=True)` path in `usage-python-can.md`, or the Config-2/B1
standalone `fwloader.py` and kernel firmware-loading paths in
`usage-xlcan.md`. Those documented paths load RAM. A separate flash path has
been proven historically, but it is outside this build/release procedure;
no flash command is provided here.

## Phase-D reproduction record

Two final isolated builds in `/tmp/cancase-phase-d-final-repro.ZWZCjj/build1`
and `build2` produced the expected MD5/SHA-256 and matched the tracked BIN with
`cmp`. Symbol, undefined-symbol and identity checks passed. Full command and
platform dry-run limits are recorded in `phase-d-verification.md`.
