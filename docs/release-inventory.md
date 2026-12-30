# Release-Stufe v0.21 — Bestandsaufnahme (Phase A)

**Checkpoint-Dokument: nur Inventar. Es wurde keine Aufräumung, Löschung, `.gitignore`-Änderung, ein Commit, Merge oder Push durchgeführt.**

## 1. Auftrag und Methode

Erfasst wurden der vollständige Dateisystembestand außerhalb `.git/`, der aktuelle Git-Index (`git ls-files`), der Git-Status sowie der v0.21-Release-Index. Die kategorisierten Listen unten enthalten jede Datei; Build- und Messartefakte sind ausdrücklich mitverzeichnet, nicht stillschweigend ausgelassen.

Verwendete Datenquellen (read-only):

```bash
find /home/edu/devel/cancase-openfw -path /home/edu/devel/cancase-openfw/.git -prune -o -type f -printf '%P\t%s\n' | sort
git -C /home/edu/devel/cancase-openfw ls-files
git -C /home/edu/devel/cancase-openfw ls-files --others --exclude-standard
git -C /home/edu/devel/cancase-openfw ls-files --others -i --exclude-standard
git -C /home/edu/devel/cancase-openfw status --short --branch
git -C /home/edu/devel/cancase-openfw ls-tree -r --name-only 392cdfd
```

## 2. Verbindliche Release-Referenz

- Release-Commit: `392cdfd1533688a4a6dac0557bf6af30c68355d0` (`feat(fw): add v0.21 RX/TX/ERR channel LEDs`).
- Aktueller `main`-Merge: `f75d25d5a1d3150e01a0eb1455f3ed1a58713632`.
- Beide Commits haben exakt denselben Tree: `c5add81ed48f90c30733debb984e94c7d65ad17c`.
- `git diff --name-status 392cdfd f75d25d` ist leer; beide enthalten 90 Dateien.
- Der ursprünglich unter `/tmp/v021-index-snapshot` exportierte Snapshot ist beim Scan nicht mehr vorhanden. Weil der Release-Commit aus diesem Index erstellt wurde und sein Tree exakt dem späteren Main-Merge entspricht, ist die **Dateiliste über Git eindeutig rekonstruierbar**.
- Der saubere Worktree `main-v021-merge` bestätigt dieselben 90 tracked Dateien.

### Aktuelles Release-Image

| Property | Wert |
|---|---|
| Pfad | `kernel/xlcan/fw/cancase-openfw.bin` |
| Größe | 37368 Bytes |
| MD5 | `a85793d985639ef1bd4e0265b54ea366` |
| SHA-256 | `dfb3af1e216d3deb3012e680d3bcdb2c9ca1ed63cb26715c8b6b5b325a58ca63` |
| Byte-Vergleich mit `HEAD` | identisch |
| `firmware/build/firmware.bin` | gleiche Größe/MD5; ebenfalls Release-Image |

## 3. Mengengerüst

| Bestand | Anzahl |
|---|---:|
| Dateien im Dateisystem vor diesem Dokument (ohne `.git/`) | 426 |
| Release-Index / aktuelle `git ls-files` | 90 |
| Davon inhaltlich modified gegenüber Release-Index | 5 |
| Nicht im Release-Index, untracked und **nicht ignoriert** | 42 |
| Nicht im Release-Index und **ignoriert** | 294 |
| Gesamt außerhalb des Release-Index vor diesem Dokument | 336 |
| Neu durch Phase A: `docs/release-inventory.md` | 1 |

Alle 426 Ausgangsdateien sind durch tracked/untracked/ignored vollständig erklärt; keine tracked Release-Datei fehlt auf der Platte.

### Statuskürzel in den Listen

| Kürzel | Bedeutung |
|---|---|
| `T` | tracked, inhaltlich unverändert gegenüber Release-Index |
| `M` | tracked und im Release-Index enthalten, aber Working-Tree-Inhalt abweichend (Shared Hunk) |
| `U` | nicht im Release-Index; untracked und nicht ignoriert |
| `I` | nicht im Release-Index; durch bestehende .gitignore ignoriert |
| `N` | neu durch diese Phase-A-Bestandsaufnahme erstellt |

## 4. Kategorienübersicht

| Primärkategorie | Dateien inkl. dieses Dokuments |
|---|---:|
| Artefakte | 199 |
| Build-Dateien/Build-Artefakte | 112 |
| Doku | 39 |
| FW-Diagnose/Probe | 7 |
| FW-Kern | 18 |
| Kernelmodul xlcan | 4 |
| Python | 17 |
| Tests | 31 |

Die Primärkategorie ist eine eindeutige Ablageklasse. Diagnose-Charakter und Release-Zugehörigkeit stehen zusätzlich im Status und in Abschnitt 5; dadurch gehen keine Sonderfälle verloren.

## 5. Probe-/Diagnose-Zusatzdateien und Shared Hunks

### 5.1 Nicht im Release-Index: 42 untracked, nicht ignorierte Dateien

**Diese 42 Dateien gehören nicht in einen v0.21-Release-Commit/Main-Merge.** Eine Löschung oder Archivierung ist erst nach dem Checkpoint und einer gesonderten Freigabe zulässig.

| Datei | Bytes | Kategorie |
|---|---:|---|
| `docs/v0.21-err-led-all.md` | 4113 | Doku |
| `docs/v0.21-err-led-blink-caninit.md` | 5325 | Doku |
| `docs/v0.21-err-led-caninit.md` | 4725 | Doku |
| `docs/v0.21-err-led-probe.md` | 5340 | Doku |
| `docs/v0.21-err-led-static.md` | 4020 | Doku |
| `firmware/build.root-backup/board_hal.d` | 209 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/candriver_core.d` | 240 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/candriver_status.d` | 244 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/candriver_tx.d` | 281 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/diag_legacy.d` | 342 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/ep0_probe.d` | 152 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/firmware.map` | 28155 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/led.d` | 260 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/main.d` | 429 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/op_dispatch.d` | 588 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/startup.d` | 31 | Build-Dateien/Build-Artefakte |
| `firmware/build.root-backup/usb_transport.d` | 111 | Build-Dateien/Build-Artefakte |
| `firmware/include/cancase/led_err_probe.h` | 268 | FW-Diagnose/Probe |
| `firmware/src/led_err_probe.c` | 1547 | FW-Diagnose/Probe |
| `firmware/test/test_err_probe_dispatch.c` | 835 | Tests |
| `firmware/test/test_led_err_all.c` | 1222 | Tests |
| `firmware/test/test_led_err_probe.c` | 2952 | Tests |
| `firmware/test/test_led_err_static.c` | 1521 | Tests |
| `fw-brief-v0.13st-stage-bisect.md` | 3277 | Doku |
| `fw-brief-v0.13wd-wdtest.md` | 2719 | Doku |
| `fw-brief-v0.14-op-0x25.md` | 5235 | Doku |
| `kernel/xlcan/test/xlcan_abnahme_ch0_v0.13.sh` | 32103 | Tests |
| `lib/python/test_v021_err_led_all.py` | 3963 | Tests |
| `lib/python/test_v021_err_led_blink_caninit.py` | 5272 | Tests |
| `lib/python/test_v021_err_led_caninit.py` | 2768 | Tests |
| `lib/python/test_v021_err_led_probe.py` | 5817 | Tests |
| `lib/python/test_v021_err_led_static.py` | 3250 | Tests |
| `lib/python/v021_err_led_all.py` | 1167 | Python |
| `lib/python/v021_err_led_blink_caninit.py` | 1646 | Python |
| `lib/python/v021_err_led_caninit.py` | 1111 | Python |
| `lib/python/v021_err_led_probe.py` | 7561 | Python |
| `lib/python/v021_err_led_static.py` | 1466 | Python |
| `tberr2_1529.log` | 5120 | Artefakte |
| `tberr_test.sh` | 2606 | FW-Diagnose/Probe |
| `tberr_test_v2.sh` | 3151 | FW-Diagnose/Probe |
| `vibe.txt` | 52 | Doku |
| `xlcan-brief-0.12-can-start.md` | 3654 | Doku |

Davon sind insbesondere:

- **21 ERR-LED-Probe-Dateien:** fünf Diagnose-Dokumente, `led_err_probe.[ch]`, vier FW-Probe-Tests sowie fünf Python-Runner und fünf zugehörige Python-Tests.
- **12 nicht ignorierte Dateien in `firmware/build.root-backup/`:** elf `.d`-Dateien und `firmware.map`; die übrigen Objektdateien desselben Verzeichnisses sind ignoriert.
- **Neun ältere/lokale Dateien:** drei FW-Briefs, ein v0.13-Abnahmeskript, `tberr2_1529.log`, zwei `tberr_test*.sh`, `vibe.txt` und `xlcan-brief-0.12-can-start.md`.

### 5.2 Im Release-Pfad enthalten, aber Working-Tree-Inhalt abweichend

Diese fünf Dateien sind **keine Zusatzdateien**, enthalten aber Probe-/Diagnose-Änderungen, die nicht im Release-Index stehen. Auch diese Shared Hunks dürfen nicht ungeprüft nach main übernommen werden.

| Datei | Diff gegen Release (+/-) | Festgestellter Inhalt |
|---|---:|---|
| `firmware/Makefile` | 66/0 | EP0-Linker-Define sowie ERR-LED-BuildTargets und Diagnose-Tests |
| `firmware/include/cancase/op_dispatch.h` | 5/0 | ERR-Probe-Deklaration unter `CANCASE_ERR_LED_PROBE` |
| `firmware/linker/nor_flash.ld` | 5/1 | bedingte EP0-SRAM-Layoutverschiebung |
| `firmware/src/main.c` | 56/2 | ERR-Idents, Task-/CAN-Init-Probepfade unter `#ifdef` |
| `firmware/src/op_dispatch.c` | 17/0 | ERR-Probe-Op-Filter unter `#ifdef` |

Das aktuell geprüfte normale BIN ist trotzdem byte-identisch mit dem Release. Das ist kein Freifahrtschein für die abweichenden Source-Hunks: Diagnose-Builds und ein späterer Commit müssen separat bewertet werden.

### 5.3 Diagnose-/Probe-Bestand, der bereits im Release-Index liegt

Diese Dateien sind **nicht** Teil der 336 Zusatzdateien und dürfen nicht mit den untracked ERR-Probe-Dateien verwechselt werden:

- `firmware/include/cancase/ep0_probe.h`
- `firmware/src/ep0_probe.c`
- `firmware/src/ep0_probe.h` — EP0-Aufnahme erfolgt im Makefile nur bei `EP0_PROBE=1`.
- `kernel/xlcan/test/xlcan_probe.py`, `kernel/xlcan/test/xlcan_idle_flood.py`, `kernel/xlcan/test/test_xlcan_v020_probe.py` — Test-/Diagnosewerkzeuge, aber tracked im Release.
- `apply_fw_m23.py`, `FW-M23.md` — ältere tracked Utility-/Doku-Dateien.
- `firmware/src/diag_legacy.c`, `firmware/include/cancase/diag_legacy.h` — produktiv in den Default-`SRCS` kompiliert, daher **nicht** als per `#ifdef` ausgeschlossene Probe einordnen.

Ein etwaiges Entfernen dieser bereits versionierten Alt-/Diagnosebestände ist eine eigene Phase-B-Entscheidung und aus dieser Bestandsaufnahme nicht ableitbar.

## 6. Artefakte, Rohdaten und historische `/tmp`-Logs

`artifacts/` enthält **198 Dateien** und ist bereits durch `.gitignore` vom Commit ausgeschlossen. Alle bleiben bei Phase A unverändert erhalten.

| Artefaktgruppe | Dateien |
|---|---:|
| `artifacts/v0.19c-python-can/` | 12 |
| `artifacts/v0.19c-python-can-attempt2/` | 11 |
| `artifacts/v0.19c-python-can-soak/` | 11 |
| `artifacts/v0.20-peek-ack/` | 36 |
| `artifacts/v0.21-led/` | 128 |

| Dateityp in `artifacts/` | Anzahl |
|---|---:|
| `.bin` | 7 |
| `.candump` | 2 |
| `.csv` | 34 |
| `.json` | 1 |
| `.log` | 79 |
| `.md` | 4 |
| `.out` | 2 |
| `.txt` | 45 |
| `<none>` | 24 |

Darin sind Logs, CSV-Rohdaten, Bestätigungen, Manifeste und sieben Diagnose-BINs. Sie sind historische Messdaten und gehören nicht in main. Vor einer späteren Löschung ist ihre Aufbewahrung in der Projektakte außerhalb des Repos sicherzustellen. Zusätzlich liegt `tberr2_1529.log` im Repo-Root und ist derzeit **nicht** ignoriert.

In den Dokumenten sind **56 historische `/tmp`-Log-/CSV-Pfade** referenziert. Beim Scan war keiner dieser Pfade mehr vorhanden; eine aktuelle `/tmp`-Suche nach `*.log` und `*.csv` lieferte jeweils 0 Treffer. Fehlende temporäre Logs dürfen nicht als gelöscht oder als in der Projektakte archiviert gelten, ohne dies gesondert zu prüfen.

<details><summary>Historische /tmp-Referenzen (56)</summary>

- `/tmp/final-suite.log` — beim Scan nicht vorhanden
- `/tmp/v019c-attempt2-full-suite.log` — beim Scan nicht vorhanden
- `/tmp/v019c-attempt2-targeted.log` — beim Scan nicht vorhanden
- `/tmp/v019c-full-suite.log` — beim Scan nicht vorhanden
- `/tmp/v019c-kernel-contract.log` — beim Scan nicht vorhanden
- `/tmp/v019c-soak-full-suite.log` — beim Scan nicht vorhanden
- `/tmp/v019c-soak-targeted.log` — beim Scan nicht vorhanden
- `/tmp/v021-complete-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-all-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-all-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-all-host.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-all-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-all-recheck.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-caninit-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-caninit-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-caninit-host-rereview.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-caninit-python-rereview.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-blink-recheck.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-caninit-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-caninit-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-caninit-host.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-caninit-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-probe-dispatch-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-probe-dispatch-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-probe-host.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-probe-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-static-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-static-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-static-host.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-static-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-err-static-recheck.log` — beim Scan nicht vorhanden
- `/tmp/v021-final-asan.log` — beim Scan nicht vorhanden
- `/tmp/v021-final-complete-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-final-host.log` — beim Scan nicht vorhanden
- `/tmp/v021-final-kernel.log` — beim Scan nicht vorhanden
- `/tmp/v021-final-release.log` — beim Scan nicht vorhanden
- `/tmp/v021-index-asan.log` — beim Scan nicht vorhanden
- `/tmp/v021-index-fw-tests.log` — beim Scan nicht vorhanden
- `/tmp/v021-index-kernel.log` — beim Scan nicht vorhanden
- `/tmp/v021-index-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-index-release.log` — beim Scan nicht vorhanden
- `/tmp/v021-normal-led-all-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-normal-led-build-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-normal-led-build-b.log` — beim Scan nicht vorhanden
- `/tmp/v021-normal-led-fw-tests.log` — beim Scan nicht vorhanden
- `/tmp/v021-normal-led-interface-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-release-all-check.log` — beim Scan nicht vorhanden
- `/tmp/v021-release-c.log` — beim Scan nicht vorhanden
- `/tmp/v021-release-caninit-check.log` — beim Scan nicht vorhanden
- `/tmp/v021-release-check-dispatch.log` — beim Scan nicht vorhanden
- `/tmp/v021-release-static-check.log` — beim Scan nicht vorhanden
- `/tmp/v021-revision2-python.log` — beim Scan nicht vorhanden
- `/tmp/v021-revision2-runner.log` — beim Scan nicht vorhanden
- `/tmp/v021-runner-tests.log` — beim Scan nicht vorhanden
- `/tmp/v021-timestamp-release-a.log` — beim Scan nicht vorhanden
- `/tmp/v021-timestamp-release-b.log` — beim Scan nicht vorhanden

</details>

## 7. Build-Dateien und Ignore-Lücken

- Vorhanden und ignoriert: `build/`, `artifacts/`, `build-probe-ALT-nicht-flashen/`, `*.o`, `*.ko`, `*.mod`, `*.mod.c`, `*.cmd`, `Module.symvers`, `modules.order`, `.pio/`, `__pycache__/`, `*.pyc`, Signierschlüssel.
- `firmware/build.root-backup/` ist nicht als Ganzes ignoriert; deshalb erscheinen `.d`-Dateien und `firmware.map` als untracked/nicht ignoriert.
- Root-`*.log` ist nicht generell ignoriert; `tberr2_1529.log` erscheint deshalb als Zusatzdatei.
- Die alten Root-Briefe, `vibe.txt`, `tberr_test*.sh` und das v0.13-Skript sind ebenfalls nicht ignoriert.
- `kernel/xlcan/MOK.priv` und `kernel/xlcan/MOK.der` sind nur als Dateinamen inventiert; ihre Inhalte wurden nicht gelesen. Sie bleiben ausgeschlossen und dürfen niemals committed werden.
- Eine Änderung der `.gitignore` ist **nicht** Bestandteil dieser Phase.

## 8. Vollständiges kategorisiertes Dateiinventar

Jede Datei außerhalb `.git/` ist genau einmal in einer Primärkategorie aufgeführt; zusätzlich ist das neue Inventar-Dokument mit `N` enthalten.

### Artefakte (199)

| Status | Datei | Bytes |
|---|---|---:|
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/SHA256SUMS` | 642 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/d3_oracle.log` | 3114 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/d4_oracle.log` | 813 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/host.log` | 2895 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/records.csv` | 3044 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/run-status.txt` | 67 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/script-pins.txt` | 902 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/summary.csv` | 1060 |
| `I` | `artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/user-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can-attempt2/script-pins.txt` | 902 |
| `I` | `artifacts/v0.19c-python-can-soak/script-pins.txt` | 872 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/ERGEBNIS.md` | 1431 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/SHA256SUMS` | 642 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/host.log` | 2488 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/records.csv` | 124666 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/run-status.txt` | 67 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/script-pins.txt` | 872 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/soak_oracle.log` | 104598 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/summary.csv` | 989 |
| `I` | `artifacts/v0.19c-python-can-soak/soak/attempt1/user-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/BEFUND.md` | 1972 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/SHA256SUMS` | 718 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/d3_oracle.log` | 3114 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/d4_oracle.log` | 808 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/host.log` | 2863 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/records.csv` | 3045 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/run-status.txt` | 65 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/script-pins.txt` | 875 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/summary.csv` | 1026 |
| `I` | `artifacts/v0.19c-python-can/d3d4/attempt1/user-confirmation.log` | 301 |
| `I` | `artifacts/v0.19c-python-can/script-pins.txt` | 875 |
| `I` | `artifacts/v0.20-peek-ack/ERGEBNIS.md` | 4327 |
| `I` | `artifacts/v0.20-peek-ack/SHA256SUMS` | 358 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/SHA256SUMS` | 405 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/a1_d3_frames.csv` | 1480 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/a1_d3_oracle.log` | 3114 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/a1_d4_oracle.log` | 732 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/a1_summary.csv` | 1173 |
| `I` | `artifacts/v0.20-peek-ack/a1/attempt1/host.log` | 7572 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/SHA256SUMS` | 560 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/abnahme.log` | 5808 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/d3.candump` | 0 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/d4.out` | 808 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/dmesg-excerpt.txt` | 1303 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/final-probe.log` | 3000 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/rootcause.md` | 2820 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt1/system-and-dmesg.txt` | 1510 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/SHA256SUMS` | 387 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/abnahme.log` | 5708 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/d3.candump` | 2150 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/d4.out` | 808 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/final-probe.log` | 1187 |
| `I` | `artifacts/v0.20-peek-ack/b1/attempt2/system.txt` | 1675 |
| `I` | `artifacts/v0.20-peek-ack/firmware-pins.txt` | 82 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1-confirmation.log` | 273 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/SHA256SUMS` | 800 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/host.log` | 4896 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/run-status.txt` | 334 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/script-pins.txt` | 1074 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3.csv` | 2083 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_diag.json` | 972 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_oracle.log` | 638519 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_polls.csv` | 795533 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_records.csv` | 945520 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_timeouts.csv` | 12 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/attempt1/user-confirmation.log` | 273 |
| `I` | `artifacts/v0.20-peek-ack/linux-soak/script-pins.txt` | 1074 |
| `I` | `artifacts/v0.21-led/d3d4/attempt1/SHA256SUMS` | 312 |
| `I` | `artifacts/v0.21-led/d3d4/attempt1/host.log` | 152 |
| `I` | `artifacts/v0.21-led/d3d4/attempt1/records.csv` | 85 |
| `I` | `artifacts/v0.21-led/d3d4/attempt1/run-status.txt` | 65 |
| `I` | `artifacts/v0.21-led/d3d4/attempt1/summary.csv` | 205 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2/d3_oracle.log` | 3190 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2/host.log` | 3289 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2/script-pins.txt` | 872 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2/user-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt2/visual-confirmation.log` | 79 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/SHA256SUMS` | 652 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/d3_oracle.log` | 3114 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/host.log` | 2925 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/records.csv` | 3038 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/run-status.txt` | 65 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/script-pins.txt` | 872 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/summary.csv` | 1080 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/user-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt3/visual-confirmation.log` | 206 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/SHA256SUMS` | 732 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/d3_oracle.log` | 3190 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/d4_oracle.log` | 765 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/host.log` | 3899 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/records.csv` | 3040 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/run-status.txt` | 65 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/script-pins.txt` | 872 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/summary.csv` | 1170 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/user-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt4/visual-confirmation.log` | 314 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/SHA256SUMS` | 732 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/d3_oracle.log` | 3190 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/d4_oracle.log` | 747 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/host.log` | 4337 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/records.csv` | 3041 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/run-status.txt` | 67 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/script-pins.txt` | 883 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/summary.csv` | 1210 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/user-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/d3d4/attempt5/visual-confirmation.log` | 530 |
| `I` | `artifacts/v0.21-led/err-all/attempt1/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-all/attempt1/host.log` | 754 |
| `I` | `artifacts/v0.21-led/err-all/attempt1/run-status.txt` | 165 |
| `I` | `artifacts/v0.21-led/err-all/attempt1/timestamps.csv` | 202 |
| `I` | `artifacts/v0.21-led/err-all/attempt1/visual-confirmation.log` | 32 |
| `I` | `artifacts/v0.21-led/err-all/cancase-openfw-errled-all.bin` | 34412 |
| `I` | `artifacts/v0.21-led/err-all/script-pins.txt` | 1801 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1-confirmation.log` | 300 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/SHA256SUMS` | 482 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/host.log` | 267 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/records.csv` | 85 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/run-status.txt` | 69 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/script-pins.txt` | 883 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/summary.csv` | 257 |
| `I` | `artifacts/v0.21-led/err-auto/attempt1/user-confirmation.log` | 300 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2-confirmation.log` | 300 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/SHA256SUMS` | 742 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/err_oracle.log` | 745 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/err_restore_oracle.log` | 676 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/host.log` | 4276 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/records.csv` | 85 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/run-status.txt` | 69 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/script-pins.txt` | 883 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/summary.csv` | 1976 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/user-confirmation.log` | 300 |
| `I` | `artifacts/v0.21-led/err-auto/attempt2/visual-confirmation.log` | 558 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt1/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt1/host.log` | 847 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt1/run-status.txt` | 247 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt1/timestamps.csv` | 224 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt1/visual-confirmation.log` | 35 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt2/SHA256SUMS` | 237 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt2/host.log` | 283 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt2/run-status.txt` | 236 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt2/timestamps.csv` | 47 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt3/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt3/host.log` | 868 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt3/run-status.txt` | 273 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt3/timestamps.csv` | 219 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt3/visual-confirmation.log` | 61 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt4/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt4/host.log` | 787 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt4/run-status.txt` | 208 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt4/timestamps.csv` | 219 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/attempt4/visual-confirmation.log` | 25 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/cancase-openfw-errled-blink-caninit.bin` | 35492 |
| `I` | `artifacts/v0.21-led/err-blink-caninit/script-pins.txt` | 2173 |
| `I` | `artifacts/v0.21-led/err-caninit/attempt1/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-caninit/attempt1/host.log` | 707 |
| `I` | `artifacts/v0.21-led/err-caninit/attempt1/run-status.txt` | 133 |
| `I` | `artifacts/v0.21-led/err-caninit/attempt1/timestamps.csv` | 195 |
| `I` | `artifacts/v0.21-led/err-caninit/attempt1/visual-confirmation.log` | 21 |
| `I` | `artifacts/v0.21-led/err-caninit/cancase-openfw-errled-all-caninit.bin` | 34540 |
| `I` | `artifacts/v0.21-led/err-caninit/script-pins.txt` | 2024 |
| `I` | `artifacts/v0.21-led/err-probe/attempt1/SHA256SUMS` | 246 |
| `I` | `artifacts/v0.21-led/err-probe/attempt1/host.log` | 250 |
| `I` | `artifacts/v0.21-led/err-probe/attempt1/run-status.txt` | 127 |
| `I` | `artifacts/v0.21-led/err-probe/attempt1/visual-confirmation.log` | 21 |
| `I` | `artifacts/v0.21-led/err-probe/attempt2/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-probe/attempt2/host.log` | 526 |
| `I` | `artifacts/v0.21-led/err-probe/attempt2/run-status.txt` | 158 |
| `I` | `artifacts/v0.21-led/err-probe/attempt2/timestamps.csv` | 136 |
| `I` | `artifacts/v0.21-led/err-probe/attempt2/visual-confirmation.log` | 21 |
| `I` | `artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe-v2.bin` | 35232 |
| `I` | `artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe-v3.bin` | 35364 |
| `I` | `artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe.bin` | 37672 |
| `I` | `artifacts/v0.21-led/err-probe/script-pins.txt` | 1205 |
| `I` | `artifacts/v0.21-led/err-static/attempt1/SHA256SUMS` | 327 |
| `I` | `artifacts/v0.21-led/err-static/attempt1/host.log` | 744 |
| `I` | `artifacts/v0.21-led/err-static/attempt1/run-status.txt` | 159 |
| `I` | `artifacts/v0.21-led/err-static/attempt1/timestamps.csv` | 195 |
| `I` | `artifacts/v0.21-led/err-static/attempt1/visual-confirmation.log` | 23 |
| `I` | `artifacts/v0.21-led/err-static/cancase-openfw-errled-static.bin` | 34416 |
| `I` | `artifacts/v0.21-led/err-static/script-pins.txt` | 1512 |
| `I` | `artifacts/v0.21-led/script-pins.txt` | 883 |
| `I` | `artifacts/v0.21-led/soak/attempt1-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/soak/attempt1/SHA256SUMS` | 654 |
| `I` | `artifacts/v0.21-led/soak/attempt1/host.log` | 3361 |
| `I` | `artifacts/v0.21-led/soak/attempt1/records.csv` | 124690 |
| `I` | `artifacts/v0.21-led/soak/attempt1/run-status.txt` | 67 |
| `I` | `artifacts/v0.21-led/soak/attempt1/script-pins.txt` | 883 |
| `I` | `artifacts/v0.21-led/soak/attempt1/soak_oracle.log` | 104517 |
| `I` | `artifacts/v0.21-led/soak/attempt1/summary.csv` | 1104 |
| `I` | `artifacts/v0.21-led/soak/attempt1/user-confirmation.log` | 296 |
| `I` | `artifacts/v0.21-led/soak/attempt1/visual-confirmation.log` | 323 |
| `U` | `tberr2_1529.log` | 5120 |

### Build-Dateien/Build-Artefakte (112)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `.gitignore` | 501 |
| `I` | `__pycache__/apply_fw_m23.cpython-314.pyc` | 6893 |
| `M` | `firmware/Makefile` | 6236 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/board_hal.o` | 13356 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/candriver_core.o` | 12656 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/candriver_status.o` | 4684 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/candriver_tx.o` | 7380 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/diag_legacy.o` | 10408 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/ep0_probe.o` | 45808 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/firmware.bin` | 59500 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/firmware.elf` | 93240 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/firmware.map` | 26411 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/main.o` | 4028 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/op_dispatch.o` | 11692 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/startup.o` | 1064 |
| `I` | `firmware/build-probe-ALT-nicht-flashen/usb_transport.o` | 6808 |
| `U` | `firmware/build.root-backup/board_hal.d` | 209 |
| `I` | `firmware/build.root-backup/board_hal.o` | 13992 |
| `U` | `firmware/build.root-backup/candriver_core.d` | 240 |
| `I` | `firmware/build.root-backup/candriver_core.o` | 12656 |
| `U` | `firmware/build.root-backup/candriver_status.d` | 244 |
| `I` | `firmware/build.root-backup/candriver_status.o` | 4684 |
| `U` | `firmware/build.root-backup/candriver_tx.d` | 281 |
| `I` | `firmware/build.root-backup/candriver_tx.o` | 8196 |
| `U` | `firmware/build.root-backup/diag_legacy.d` | 342 |
| `I` | `firmware/build.root-backup/diag_legacy.o` | 10408 |
| `U` | `firmware/build.root-backup/ep0_probe.d` | 152 |
| `I` | `firmware/build.root-backup/ep0_probe.o` | 45808 |
| `U` | `firmware/build.root-backup/firmware.map` | 28155 |
| `U` | `firmware/build.root-backup/led.d` | 260 |
| `I` | `firmware/build.root-backup/led.o` | 1980 |
| `U` | `firmware/build.root-backup/main.d` | 429 |
| `I` | `firmware/build.root-backup/main.o` | 4264 |
| `U` | `firmware/build.root-backup/op_dispatch.d` | 588 |
| `I` | `firmware/build.root-backup/op_dispatch.o` | 13044 |
| `U` | `firmware/build.root-backup/startup.d` | 31 |
| `I` | `firmware/build.root-backup/startup.o` | 1064 |
| `U` | `firmware/build.root-backup/usb_transport.d` | 111 |
| `I` | `firmware/build.root-backup/usb_transport.o` | 7688 |
| `I` | `firmware/build/board_hal.d` | 209 |
| `I` | `firmware/build/board_hal.o` | 13992 |
| `I` | `firmware/build/candriver_core.d` | 240 |
| `I` | `firmware/build/candriver_core.o` | 12656 |
| `I` | `firmware/build/candriver_status.d` | 244 |
| `I` | `firmware/build/candriver_status.o` | 4684 |
| `I` | `firmware/build/candriver_tx.d` | 281 |
| `I` | `firmware/build/candriver_tx.o` | 8196 |
| `I` | `firmware/build/diag_legacy.d` | 342 |
| `I` | `firmware/build/diag_legacy.o` | 10408 |
| `I` | `firmware/build/firmware.bin` | 37368 |
| `I` | `firmware/build/firmware.elf` | 90264 |
| `I` | `firmware/build/firmware.map` | 21913 |
| `I` | `firmware/build/led.d` | 260 |
| `I` | `firmware/build/led.o` | 1980 |
| `I` | `firmware/build/main.d` | 429 |
| `I` | `firmware/build/main.o` | 4264 |
| `I` | `firmware/build/op_dispatch.d` | 531 |
| `I` | `firmware/build/op_dispatch.o` | 12756 |
| `I` | `firmware/build/startup.d` | 31 |
| `I` | `firmware/build/startup.o` | 1064 |
| `I` | `firmware/build/usb_transport.d` | 111 |
| `I` | `firmware/build/usb_transport.o` | 7688 |
| `M` | `firmware/linker/nor_flash.ld` | 1925 |
| `I` | `kernel/xlcan/..module-common.o.cmd` | 72067 |
| `I` | `kernel/xlcan/.Module.symvers.cmd` | 205 |
| `I` | `kernel/xlcan/.module-common.o` | 13296 |
| `I` | `kernel/xlcan/.modules.order.cmd` | 65 |
| `I` | `kernel/xlcan/.xlcan.ko.cmd` | 207 |
| `I` | `kernel/xlcan/.xlcan.mod.cmd` | 95 |
| `I` | `kernel/xlcan/.xlcan.mod.o.cmd` | 70497 |
| `I` | `kernel/xlcan/.xlcan.o.cmd` | 103828 |
| `I` | `kernel/xlcan/MOK.der` | 923 |
| `I` | `kernel/xlcan/MOK.priv` | 1704 |
| `I` | `kernel/xlcan/Module.symvers` | 0 |
| `T` | `kernel/xlcan/fw/cancase-openfw.bin` | 37368 |
| `I` | `kernel/xlcan/modules.order` | 8 |
| `I` | `kernel/xlcan/test/__pycache__/test_xlcan_v020_probe.cpython-314.pyc` | 10804 |
| `I` | `kernel/xlcan/test/__pycache__/xlcan_idle_flood.cpython-314.pyc` | 7060 |
| `I` | `kernel/xlcan/test/__pycache__/xlcan_oracle.cpython-314.pyc` | 13992 |
| `I` | `kernel/xlcan/test/__pycache__/xlcan_probe.cpython-314.pyc` | 45433 |
| `I` | `kernel/xlcan/xlcan.ko` | 1020294 |
| `I` | `kernel/xlcan/xlcan.mod` | 10 |
| `I` | `kernel/xlcan/xlcan.mod.c` | 5594 |
| `I` | `kernel/xlcan/xlcan.mod.o` | 163376 |
| `I` | `kernel/xlcan/xlcan.o` | 850296 |
| `I` | `lib/python/__pycache__/cancase_interface.cpython-314.pyc` | 44254 |
| `I` | `lib/python/__pycache__/fwloader.cpython-314.pyc` | 26627 |
| `I` | `lib/python/__pycache__/test_cancase_interface.cpython-314.pyc` | 42131 |
| `I` | `lib/python/__pycache__/test_v019c_hardware.cpython-314.pyc` | 15896 |
| `I` | `lib/python/__pycache__/test_v019c_hardware_attempt2.cpython-314.pyc` | 17805 |
| `I` | `lib/python/__pycache__/test_v019c_soak.cpython-314.pyc` | 21968 |
| `I` | `lib/python/__pycache__/test_v020_config1.cpython-314.pyc` | 22418 |
| `I` | `lib/python/__pycache__/test_v020_linux_soak.cpython-314.pyc` | 70216 |
| `I` | `lib/python/__pycache__/test_v020_peek_ack.cpython-314.pyc` | 36738 |
| `I` | `lib/python/__pycache__/test_v021_err_led_all.cpython-314.pyc` | 7781 |
| `I` | `lib/python/__pycache__/test_v021_err_led_blink_caninit.cpython-314.pyc` | 10573 |
| `I` | `lib/python/__pycache__/test_v021_err_led_caninit.cpython-314.pyc` | 6202 |
| `I` | `lib/python/__pycache__/test_v021_err_led_probe.cpython-314.pyc` | 13156 |
| `I` | `lib/python/__pycache__/test_v021_err_led_static.cpython-314.pyc` | 6928 |
| `I` | `lib/python/__pycache__/test_v021_hardware.cpython-314.pyc` | 58023 |
| `I` | `lib/python/__pycache__/v019c_hardware.cpython-314.pyc` | 34853 |
| `I` | `lib/python/__pycache__/v019c_hardware_attempt2.cpython-314.pyc` | 35374 |
| `I` | `lib/python/__pycache__/v019c_soak.cpython-314.pyc` | 35481 |
| `I` | `lib/python/__pycache__/v020_config1.cpython-314.pyc` | 33950 |
| `I` | `lib/python/__pycache__/v020_linux_soak.cpython-314.pyc` | 56138 |
| `I` | `lib/python/__pycache__/v020_peek_ack.cpython-314.pyc` | 16460 |
| `I` | `lib/python/__pycache__/v021_err_led_all.cpython-314.pyc` | 1682 |
| `I` | `lib/python/__pycache__/v021_err_led_blink_caninit.cpython-314.pyc` | 2191 |
| `I` | `lib/python/__pycache__/v021_err_led_caninit.cpython-314.pyc` | 1685 |
| `I` | `lib/python/__pycache__/v021_err_led_probe.cpython-314.pyc` | 13614 |
| `I` | `lib/python/__pycache__/v021_err_led_static.cpython-314.pyc` | 2267 |
| `I` | `lib/python/__pycache__/v021_hardware.cpython-314.pyc` | 52115 |

### Doku (39)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `FW-M23.md` | 2324 |
| `T` | `LICENSES/GPL-2.0.txt` | 17701 |
| `T` | `LICENSES/MIT.txt` | 1072 |
| `T` | `LICENSES/README.md` | 586 |
| `T` | `README.md` | 5590 |
| `T` | `docs/ARCHITECTURE.md` | 3042 |
| `T` | `docs/INTEROP.md` | 1937 |
| `T` | `docs/PROTOCOL.md` | 19687 |
| `T` | `docs/RX_ENGINE_CH0.md` | 24943 |
| `N` | `docs/release-inventory.md` | neu |
| `T` | `docs/v0.19c-attempt2-offline-report.md` | 1599 |
| `T` | `docs/v0.19c-attempt2-preregistration.md` | 3918 |
| `T` | `docs/v0.19c-hardware-report.md` | 2979 |
| `T` | `docs/v0.19c-offline-report.md` | 4042 |
| `T` | `docs/v0.19c-preregistration.md` | 3361 |
| `T` | `docs/v0.19c-soak-offline-report.md` | 2311 |
| `T` | `docs/v0.19c-soak-preregistration.md` | 3805 |
| `T` | `docs/v0.20-offline-verification.md` | 5355 |
| `T` | `docs/v0.20-preregistration.md` | 3247 |
| `U` | `docs/v0.21-err-led-all.md` | 4113 |
| `U` | `docs/v0.21-err-led-blink-caninit.md` | 5325 |
| `U` | `docs/v0.21-err-led-caninit.md` | 4725 |
| `U` | `docs/v0.21-err-led-probe.md` | 5340 |
| `U` | `docs/v0.21-err-led-static.md` | 4020 |
| `T` | `docs/v0.21-final-report.md` | 5955 |
| `T` | `docs/v0.21-normal-led-preregistration.md` | 8188 |
| `T` | `docs/v0.21-normal-led-result.md` | 3903 |
| `T` | `docs/v0.21-offline-report.md` | 5655 |
| `T` | `docs/v0.21-preregistration-history.md` | 1402 |
| `T` | `docs/v0.21-preregistration.md` | 5586 |
| `T` | `firmware/README.md` | 6554 |
| `U` | `fw-brief-v0.13st-stage-bisect.md` | 3277 |
| `U` | `fw-brief-v0.13wd-wdtest.md` | 2719 |
| `U` | `fw-brief-v0.14-op-0x25.md` | 5235 |
| `T` | `kernel/xlcan/README.md` | 22048 |
| `T` | `kernel/xlcan/docs/CONCEPT.md` | 8547 |
| `T` | `kernel/xlcan/docs/PROTOCOL.md` | 19047 |
| `U` | `vibe.txt` | 52 |
| `U` | `xlcan-brief-0.12-can-start.md` | 3654 |

### FW-Diagnose/Probe (7)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `firmware/include/cancase/ep0_probe.h` | 5413 |
| `U` | `firmware/include/cancase/led_err_probe.h` | 268 |
| `T` | `firmware/src/ep0_probe.c` | 146561 |
| `T` | `firmware/src/ep0_probe.h` | 5413 |
| `U` | `firmware/src/led_err_probe.c` | 1547 |
| `U` | `tberr_test.sh` | 2606 |
| `U` | `tberr_test_v2.sh` | 3151 |

### FW-Kern (18)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `firmware/include/cancase/board_hal.h` | 8182 |
| `T` | `firmware/include/cancase/candriver.h` | 6082 |
| `T` | `firmware/include/cancase/candriver_internal.h` | 5622 |
| `T` | `firmware/include/cancase/diag_legacy.h` | 1013 |
| `T` | `firmware/include/cancase/led.h` | 3097 |
| `M` | `firmware/include/cancase/op_dispatch.h` | 3085 |
| `T` | `firmware/include/cancase/usb_backend.h` | 804 |
| `T` | `firmware/include/cancase/usb_transport.h` | 4738 |
| `T` | `firmware/src/board_hal.c` | 17025 |
| `T` | `firmware/src/candriver_core.c` | 15064 |
| `T` | `firmware/src/candriver_status.c` | 3342 |
| `T` | `firmware/src/candriver_tx.c` | 10176 |
| `T` | `firmware/src/diag_legacy.c` | 22815 |
| `T` | `firmware/src/led.c` | 2258 |
| `M` | `firmware/src/main.c` | 10410 |
| `M` | `firmware/src/op_dispatch.c` | 26498 |
| `T` | `firmware/src/startup.S` | 1779 |
| `T` | `firmware/src/usb_transport.c` | 9865 |

### Kernelmodul xlcan (4)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `kernel/xlcan/Makefile` | 849 |
| `T` | `kernel/xlcan/dkms.conf` | 505 |
| `T` | `kernel/xlcan/sign-module.sh` | 2431 |
| `T` | `kernel/xlcan/xlcan.c` | 86190 |

### Python (17)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `apply_fw_m23.py` | 6221 |
| `T` | `lib/examples/identify.py` | 854 |
| `T` | `lib/examples/load_and_start.py` | 1085 |
| `T` | `lib/python/cancase_interface.py` | 31267 |
| `T` | `lib/python/fwloader.py` | 21016 |
| `T` | `lib/python/v019c_hardware.py` | 19248 |
| `T` | `lib/python/v019c_hardware_attempt2.py` | 19601 |
| `T` | `lib/python/v019c_soak.py` | 19463 |
| `T` | `lib/python/v020_config1.py` | 21857 |
| `T` | `lib/python/v020_linux_soak.py` | 39151 |
| `T` | `lib/python/v020_peek_ack.py` | 12573 |
| `U` | `lib/python/v021_err_led_all.py` | 1167 |
| `U` | `lib/python/v021_err_led_blink_caninit.py` | 1646 |
| `U` | `lib/python/v021_err_led_caninit.py` | 1111 |
| `U` | `lib/python/v021_err_led_probe.py` | 7561 |
| `U` | `lib/python/v021_err_led_static.py` | 1466 |
| `T` | `lib/python/v021_hardware.py` | 31347 |

### Tests (31)

| Status | Datei | Bytes |
|---|---|---:|
| `T` | `firmware/test/hal_stubs.c` | 5717 |
| `T` | `firmware/test/test_candriver.c` | 45582 |
| `U` | `firmware/test/test_err_probe_dispatch.c` | 835 |
| `U` | `firmware/test/test_led_err_all.c` | 1222 |
| `U` | `firmware/test/test_led_err_probe.c` | 2952 |
| `U` | `firmware/test/test_led_err_static.c` | 1521 |
| `T` | `firmware/test/test_replylimit.c` | 1541 |
| `T` | `firmware/test/test_slcan.c` | 15284 |
| `T` | `firmware/test/test_usb_transport.c` | 9326 |
| `T` | `firmware/test/usb_transport_host.c` | 2165 |
| `T` | `firmware/test/usb_transport_host.h` | 864 |
| `T` | `kernel/xlcan/test/test_xlcan_v020_probe.py` | 4645 |
| `T` | `kernel/xlcan/test/xlcan_abnahme_ch0.sh` | 24309 |
| `U` | `kernel/xlcan/test/xlcan_abnahme_ch0_v0.13.sh` | 32103 |
| `T` | `kernel/xlcan/test/xlcan_idle_flood.py` | 3942 |
| `T` | `kernel/xlcan/test/xlcan_oracle.py` | 10220 |
| `T` | `kernel/xlcan/test/xlcan_probe.py` | 33356 |
| `T` | `kernel/xlcan/test/xlcan_smoketest.sh` | 1566 |
| `T` | `lib/python/test_cancase_interface.py` | 20682 |
| `T` | `lib/python/test_v019c_hardware.py` | 7897 |
| `T` | `lib/python/test_v019c_hardware_attempt2.py` | 8983 |
| `T` | `lib/python/test_v019c_soak.py` | 10722 |
| `T` | `lib/python/test_v020_config1.py` | 10304 |
| `T` | `lib/python/test_v020_linux_soak.py` | 34156 |
| `T` | `lib/python/test_v020_peek_ack.py` | 17396 |
| `U` | `lib/python/test_v021_err_led_all.py` | 3963 |
| `U` | `lib/python/test_v021_err_led_blink_caninit.py` | 5272 |
| `U` | `lib/python/test_v021_err_led_caninit.py` | 2768 |
| `U` | `lib/python/test_v021_err_led_probe.py` | 5817 |
| `U` | `lib/python/test_v021_err_led_static.py` | 3250 |
| `T` | `lib/python/test_v021_hardware.py` | 25921 |

## 9. Anhang A — aktuelles `git ls-files` (90 Release-Pfade)

```text
.gitignore
FW-M23.md
LICENSES/GPL-2.0.txt
LICENSES/MIT.txt
LICENSES/README.md
README.md
apply_fw_m23.py
docs/ARCHITECTURE.md
docs/INTEROP.md
docs/PROTOCOL.md
docs/RX_ENGINE_CH0.md
docs/v0.19c-attempt2-offline-report.md
docs/v0.19c-attempt2-preregistration.md
docs/v0.19c-hardware-report.md
docs/v0.19c-offline-report.md
docs/v0.19c-preregistration.md
docs/v0.19c-soak-offline-report.md
docs/v0.19c-soak-preregistration.md
docs/v0.20-offline-verification.md
docs/v0.20-preregistration.md
docs/v0.21-final-report.md
docs/v0.21-normal-led-preregistration.md
docs/v0.21-normal-led-result.md
docs/v0.21-offline-report.md
docs/v0.21-preregistration-history.md
docs/v0.21-preregistration.md
firmware/Makefile
firmware/README.md
firmware/include/cancase/board_hal.h
firmware/include/cancase/candriver.h
firmware/include/cancase/candriver_internal.h
firmware/include/cancase/diag_legacy.h
firmware/include/cancase/ep0_probe.h
firmware/include/cancase/led.h
firmware/include/cancase/op_dispatch.h
firmware/include/cancase/usb_backend.h
firmware/include/cancase/usb_transport.h
firmware/linker/nor_flash.ld
firmware/src/board_hal.c
firmware/src/candriver_core.c
firmware/src/candriver_status.c
firmware/src/candriver_tx.c
firmware/src/diag_legacy.c
firmware/src/ep0_probe.c
firmware/src/ep0_probe.h
firmware/src/led.c
firmware/src/main.c
firmware/src/op_dispatch.c
firmware/src/startup.S
firmware/src/usb_transport.c
firmware/test/hal_stubs.c
firmware/test/test_candriver.c
firmware/test/test_replylimit.c
firmware/test/test_slcan.c
firmware/test/test_usb_transport.c
firmware/test/usb_transport_host.c
firmware/test/usb_transport_host.h
kernel/xlcan/Makefile
kernel/xlcan/README.md
kernel/xlcan/dkms.conf
kernel/xlcan/docs/CONCEPT.md
kernel/xlcan/docs/PROTOCOL.md
kernel/xlcan/fw/cancase-openfw.bin
kernel/xlcan/sign-module.sh
kernel/xlcan/test/test_xlcan_v020_probe.py
kernel/xlcan/test/xlcan_abnahme_ch0.sh
kernel/xlcan/test/xlcan_idle_flood.py
kernel/xlcan/test/xlcan_oracle.py
kernel/xlcan/test/xlcan_probe.py
kernel/xlcan/test/xlcan_smoketest.sh
kernel/xlcan/xlcan.c
lib/examples/identify.py
lib/examples/load_and_start.py
lib/python/cancase_interface.py
lib/python/fwloader.py
lib/python/test_cancase_interface.py
lib/python/test_v019c_hardware.py
lib/python/test_v019c_hardware_attempt2.py
lib/python/test_v019c_soak.py
lib/python/test_v020_config1.py
lib/python/test_v020_linux_soak.py
lib/python/test_v020_peek_ack.py
lib/python/test_v021_hardware.py
lib/python/v019c_hardware.py
lib/python/v019c_hardware_attempt2.py
lib/python/v019c_soak.py
lib/python/v020_config1.py
lib/python/v020_linux_soak.py
lib/python/v020_peek_ack.py
lib/python/v021_hardware.py
```

## 10. Anhang B — vollständige Liste der 294 ignorierten Nicht-Release-Dateien

Diese Liste macht die zweite Hälfte der 336 Nicht-Release-Dateien explizit; die ersten 42 stehen in Abschnitt 5.1.

```text
__pycache__/apply_fw_m23.cpython-314.pyc
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2-confirmation.log
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/SHA256SUMS
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/d3_oracle.log
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/d4_oracle.log
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/host.log
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/records.csv
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/run-status.txt
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/script-pins.txt
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/summary.csv
artifacts/v0.19c-python-can-attempt2/d3d4/attempt2/user-confirmation.log
artifacts/v0.19c-python-can-attempt2/script-pins.txt
artifacts/v0.19c-python-can-soak/script-pins.txt
artifacts/v0.19c-python-can-soak/soak/attempt1-confirmation.log
artifacts/v0.19c-python-can-soak/soak/attempt1/ERGEBNIS.md
artifacts/v0.19c-python-can-soak/soak/attempt1/SHA256SUMS
artifacts/v0.19c-python-can-soak/soak/attempt1/host.log
artifacts/v0.19c-python-can-soak/soak/attempt1/records.csv
artifacts/v0.19c-python-can-soak/soak/attempt1/run-status.txt
artifacts/v0.19c-python-can-soak/soak/attempt1/script-pins.txt
artifacts/v0.19c-python-can-soak/soak/attempt1/soak_oracle.log
artifacts/v0.19c-python-can-soak/soak/attempt1/summary.csv
artifacts/v0.19c-python-can-soak/soak/attempt1/user-confirmation.log
artifacts/v0.19c-python-can/d3d4/attempt1-confirmation.log
artifacts/v0.19c-python-can/d3d4/attempt1/BEFUND.md
artifacts/v0.19c-python-can/d3d4/attempt1/SHA256SUMS
artifacts/v0.19c-python-can/d3d4/attempt1/d3_oracle.log
artifacts/v0.19c-python-can/d3d4/attempt1/d4_oracle.log
artifacts/v0.19c-python-can/d3d4/attempt1/host.log
artifacts/v0.19c-python-can/d3d4/attempt1/records.csv
artifacts/v0.19c-python-can/d3d4/attempt1/run-status.txt
artifacts/v0.19c-python-can/d3d4/attempt1/script-pins.txt
artifacts/v0.19c-python-can/d3d4/attempt1/summary.csv
artifacts/v0.19c-python-can/d3d4/attempt1/user-confirmation.log
artifacts/v0.19c-python-can/script-pins.txt
artifacts/v0.20-peek-ack/ERGEBNIS.md
artifacts/v0.20-peek-ack/SHA256SUMS
artifacts/v0.20-peek-ack/a1/attempt1/SHA256SUMS
artifacts/v0.20-peek-ack/a1/attempt1/a1_d3_frames.csv
artifacts/v0.20-peek-ack/a1/attempt1/a1_d3_oracle.log
artifacts/v0.20-peek-ack/a1/attempt1/a1_d4_oracle.log
artifacts/v0.20-peek-ack/a1/attempt1/a1_summary.csv
artifacts/v0.20-peek-ack/a1/attempt1/host.log
artifacts/v0.20-peek-ack/b1/attempt1/SHA256SUMS
artifacts/v0.20-peek-ack/b1/attempt1/abnahme.log
artifacts/v0.20-peek-ack/b1/attempt1/d3.candump
artifacts/v0.20-peek-ack/b1/attempt1/d4.out
artifacts/v0.20-peek-ack/b1/attempt1/dmesg-excerpt.txt
artifacts/v0.20-peek-ack/b1/attempt1/final-probe.log
artifacts/v0.20-peek-ack/b1/attempt1/rootcause.md
artifacts/v0.20-peek-ack/b1/attempt1/system-and-dmesg.txt
artifacts/v0.20-peek-ack/b1/attempt2/SHA256SUMS
artifacts/v0.20-peek-ack/b1/attempt2/abnahme.log
artifacts/v0.20-peek-ack/b1/attempt2/d3.candump
artifacts/v0.20-peek-ack/b1/attempt2/d4.out
artifacts/v0.20-peek-ack/b1/attempt2/final-probe.log
artifacts/v0.20-peek-ack/b1/attempt2/system.txt
artifacts/v0.20-peek-ack/firmware-pins.txt
artifacts/v0.20-peek-ack/linux-soak/attempt1-confirmation.log
artifacts/v0.20-peek-ack/linux-soak/attempt1/SHA256SUMS
artifacts/v0.20-peek-ack/linux-soak/attempt1/host.log
artifacts/v0.20-peek-ack/linux-soak/attempt1/run-status.txt
artifacts/v0.20-peek-ack/linux-soak/attempt1/script-pins.txt
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3.csv
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_diag.json
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_oracle.log
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_polls.csv
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_records.csv
artifacts/v0.20-peek-ack/linux-soak/attempt1/t3_timeouts.csv
artifacts/v0.20-peek-ack/linux-soak/attempt1/user-confirmation.log
artifacts/v0.20-peek-ack/linux-soak/script-pins.txt
artifacts/v0.21-led/d3d4/attempt1/SHA256SUMS
artifacts/v0.21-led/d3d4/attempt1/host.log
artifacts/v0.21-led/d3d4/attempt1/records.csv
artifacts/v0.21-led/d3d4/attempt1/run-status.txt
artifacts/v0.21-led/d3d4/attempt1/summary.csv
artifacts/v0.21-led/d3d4/attempt2-confirmation.log
artifacts/v0.21-led/d3d4/attempt2/d3_oracle.log
artifacts/v0.21-led/d3d4/attempt2/host.log
artifacts/v0.21-led/d3d4/attempt2/script-pins.txt
artifacts/v0.21-led/d3d4/attempt2/user-confirmation.log
artifacts/v0.21-led/d3d4/attempt2/visual-confirmation.log
artifacts/v0.21-led/d3d4/attempt3-confirmation.log
artifacts/v0.21-led/d3d4/attempt3/SHA256SUMS
artifacts/v0.21-led/d3d4/attempt3/d3_oracle.log
artifacts/v0.21-led/d3d4/attempt3/host.log
artifacts/v0.21-led/d3d4/attempt3/records.csv
artifacts/v0.21-led/d3d4/attempt3/run-status.txt
artifacts/v0.21-led/d3d4/attempt3/script-pins.txt
artifacts/v0.21-led/d3d4/attempt3/summary.csv
artifacts/v0.21-led/d3d4/attempt3/user-confirmation.log
artifacts/v0.21-led/d3d4/attempt3/visual-confirmation.log
artifacts/v0.21-led/d3d4/attempt4-confirmation.log
artifacts/v0.21-led/d3d4/attempt4/SHA256SUMS
artifacts/v0.21-led/d3d4/attempt4/d3_oracle.log
artifacts/v0.21-led/d3d4/attempt4/d4_oracle.log
artifacts/v0.21-led/d3d4/attempt4/host.log
artifacts/v0.21-led/d3d4/attempt4/records.csv
artifacts/v0.21-led/d3d4/attempt4/run-status.txt
artifacts/v0.21-led/d3d4/attempt4/script-pins.txt
artifacts/v0.21-led/d3d4/attempt4/summary.csv
artifacts/v0.21-led/d3d4/attempt4/user-confirmation.log
artifacts/v0.21-led/d3d4/attempt4/visual-confirmation.log
artifacts/v0.21-led/d3d4/attempt5-confirmation.log
artifacts/v0.21-led/d3d4/attempt5/SHA256SUMS
artifacts/v0.21-led/d3d4/attempt5/d3_oracle.log
artifacts/v0.21-led/d3d4/attempt5/d4_oracle.log
artifacts/v0.21-led/d3d4/attempt5/host.log
artifacts/v0.21-led/d3d4/attempt5/records.csv
artifacts/v0.21-led/d3d4/attempt5/run-status.txt
artifacts/v0.21-led/d3d4/attempt5/script-pins.txt
artifacts/v0.21-led/d3d4/attempt5/summary.csv
artifacts/v0.21-led/d3d4/attempt5/user-confirmation.log
artifacts/v0.21-led/d3d4/attempt5/visual-confirmation.log
artifacts/v0.21-led/err-all/attempt1/SHA256SUMS
artifacts/v0.21-led/err-all/attempt1/host.log
artifacts/v0.21-led/err-all/attempt1/run-status.txt
artifacts/v0.21-led/err-all/attempt1/timestamps.csv
artifacts/v0.21-led/err-all/attempt1/visual-confirmation.log
artifacts/v0.21-led/err-all/cancase-openfw-errled-all.bin
artifacts/v0.21-led/err-all/script-pins.txt
artifacts/v0.21-led/err-auto/attempt1-confirmation.log
artifacts/v0.21-led/err-auto/attempt1/SHA256SUMS
artifacts/v0.21-led/err-auto/attempt1/host.log
artifacts/v0.21-led/err-auto/attempt1/records.csv
artifacts/v0.21-led/err-auto/attempt1/run-status.txt
artifacts/v0.21-led/err-auto/attempt1/script-pins.txt
artifacts/v0.21-led/err-auto/attempt1/summary.csv
artifacts/v0.21-led/err-auto/attempt1/user-confirmation.log
artifacts/v0.21-led/err-auto/attempt2-confirmation.log
artifacts/v0.21-led/err-auto/attempt2/SHA256SUMS
artifacts/v0.21-led/err-auto/attempt2/err_oracle.log
artifacts/v0.21-led/err-auto/attempt2/err_restore_oracle.log
artifacts/v0.21-led/err-auto/attempt2/host.log
artifacts/v0.21-led/err-auto/attempt2/records.csv
artifacts/v0.21-led/err-auto/attempt2/run-status.txt
artifacts/v0.21-led/err-auto/attempt2/script-pins.txt
artifacts/v0.21-led/err-auto/attempt2/summary.csv
artifacts/v0.21-led/err-auto/attempt2/user-confirmation.log
artifacts/v0.21-led/err-auto/attempt2/visual-confirmation.log
artifacts/v0.21-led/err-blink-caninit/attempt1/SHA256SUMS
artifacts/v0.21-led/err-blink-caninit/attempt1/host.log
artifacts/v0.21-led/err-blink-caninit/attempt1/run-status.txt
artifacts/v0.21-led/err-blink-caninit/attempt1/timestamps.csv
artifacts/v0.21-led/err-blink-caninit/attempt1/visual-confirmation.log
artifacts/v0.21-led/err-blink-caninit/attempt2/SHA256SUMS
artifacts/v0.21-led/err-blink-caninit/attempt2/host.log
artifacts/v0.21-led/err-blink-caninit/attempt2/run-status.txt
artifacts/v0.21-led/err-blink-caninit/attempt2/timestamps.csv
artifacts/v0.21-led/err-blink-caninit/attempt3/SHA256SUMS
artifacts/v0.21-led/err-blink-caninit/attempt3/host.log
artifacts/v0.21-led/err-blink-caninit/attempt3/run-status.txt
artifacts/v0.21-led/err-blink-caninit/attempt3/timestamps.csv
artifacts/v0.21-led/err-blink-caninit/attempt3/visual-confirmation.log
artifacts/v0.21-led/err-blink-caninit/attempt4/SHA256SUMS
artifacts/v0.21-led/err-blink-caninit/attempt4/host.log
artifacts/v0.21-led/err-blink-caninit/attempt4/run-status.txt
artifacts/v0.21-led/err-blink-caninit/attempt4/timestamps.csv
artifacts/v0.21-led/err-blink-caninit/attempt4/visual-confirmation.log
artifacts/v0.21-led/err-blink-caninit/cancase-openfw-errled-blink-caninit.bin
artifacts/v0.21-led/err-blink-caninit/script-pins.txt
artifacts/v0.21-led/err-caninit/attempt1/SHA256SUMS
artifacts/v0.21-led/err-caninit/attempt1/host.log
artifacts/v0.21-led/err-caninit/attempt1/run-status.txt
artifacts/v0.21-led/err-caninit/attempt1/timestamps.csv
artifacts/v0.21-led/err-caninit/attempt1/visual-confirmation.log
artifacts/v0.21-led/err-caninit/cancase-openfw-errled-all-caninit.bin
artifacts/v0.21-led/err-caninit/script-pins.txt
artifacts/v0.21-led/err-probe/attempt1/SHA256SUMS
artifacts/v0.21-led/err-probe/attempt1/host.log
artifacts/v0.21-led/err-probe/attempt1/run-status.txt
artifacts/v0.21-led/err-probe/attempt1/visual-confirmation.log
artifacts/v0.21-led/err-probe/attempt2/SHA256SUMS
artifacts/v0.21-led/err-probe/attempt2/host.log
artifacts/v0.21-led/err-probe/attempt2/run-status.txt
artifacts/v0.21-led/err-probe/attempt2/timestamps.csv
artifacts/v0.21-led/err-probe/attempt2/visual-confirmation.log
artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe-v2.bin
artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe-v3.bin
artifacts/v0.21-led/err-probe/cancase-openfw-errled-probe.bin
artifacts/v0.21-led/err-probe/script-pins.txt
artifacts/v0.21-led/err-static/attempt1/SHA256SUMS
artifacts/v0.21-led/err-static/attempt1/host.log
artifacts/v0.21-led/err-static/attempt1/run-status.txt
artifacts/v0.21-led/err-static/attempt1/timestamps.csv
artifacts/v0.21-led/err-static/attempt1/visual-confirmation.log
artifacts/v0.21-led/err-static/cancase-openfw-errled-static.bin
artifacts/v0.21-led/err-static/script-pins.txt
artifacts/v0.21-led/script-pins.txt
artifacts/v0.21-led/soak/attempt1-confirmation.log
artifacts/v0.21-led/soak/attempt1/SHA256SUMS
artifacts/v0.21-led/soak/attempt1/host.log
artifacts/v0.21-led/soak/attempt1/records.csv
artifacts/v0.21-led/soak/attempt1/run-status.txt
artifacts/v0.21-led/soak/attempt1/script-pins.txt
artifacts/v0.21-led/soak/attempt1/soak_oracle.log
artifacts/v0.21-led/soak/attempt1/summary.csv
artifacts/v0.21-led/soak/attempt1/user-confirmation.log
artifacts/v0.21-led/soak/attempt1/visual-confirmation.log
firmware/build-probe-ALT-nicht-flashen/board_hal.o
firmware/build-probe-ALT-nicht-flashen/candriver_core.o
firmware/build-probe-ALT-nicht-flashen/candriver_status.o
firmware/build-probe-ALT-nicht-flashen/candriver_tx.o
firmware/build-probe-ALT-nicht-flashen/diag_legacy.o
firmware/build-probe-ALT-nicht-flashen/ep0_probe.o
firmware/build-probe-ALT-nicht-flashen/firmware.bin
firmware/build-probe-ALT-nicht-flashen/firmware.elf
firmware/build-probe-ALT-nicht-flashen/firmware.map
firmware/build-probe-ALT-nicht-flashen/main.o
firmware/build-probe-ALT-nicht-flashen/op_dispatch.o
firmware/build-probe-ALT-nicht-flashen/startup.o
firmware/build-probe-ALT-nicht-flashen/usb_transport.o
firmware/build.root-backup/board_hal.o
firmware/build.root-backup/candriver_core.o
firmware/build.root-backup/candriver_status.o
firmware/build.root-backup/candriver_tx.o
firmware/build.root-backup/diag_legacy.o
firmware/build.root-backup/ep0_probe.o
firmware/build.root-backup/led.o
firmware/build.root-backup/main.o
firmware/build.root-backup/op_dispatch.o
firmware/build.root-backup/startup.o
firmware/build.root-backup/usb_transport.o
firmware/build/board_hal.d
firmware/build/board_hal.o
firmware/build/candriver_core.d
firmware/build/candriver_core.o
firmware/build/candriver_status.d
firmware/build/candriver_status.o
firmware/build/candriver_tx.d
firmware/build/candriver_tx.o
firmware/build/diag_legacy.d
firmware/build/diag_legacy.o
firmware/build/firmware.bin
firmware/build/firmware.elf
firmware/build/firmware.map
firmware/build/led.d
firmware/build/led.o
firmware/build/main.d
firmware/build/main.o
firmware/build/op_dispatch.d
firmware/build/op_dispatch.o
firmware/build/startup.d
firmware/build/startup.o
firmware/build/usb_transport.d
firmware/build/usb_transport.o
kernel/xlcan/..module-common.o.cmd
kernel/xlcan/.Module.symvers.cmd
kernel/xlcan/.module-common.o
kernel/xlcan/.modules.order.cmd
kernel/xlcan/.xlcan.ko.cmd
kernel/xlcan/.xlcan.mod.cmd
kernel/xlcan/.xlcan.mod.o.cmd
kernel/xlcan/.xlcan.o.cmd
kernel/xlcan/MOK.der
kernel/xlcan/MOK.priv
kernel/xlcan/Module.symvers
kernel/xlcan/modules.order
kernel/xlcan/test/__pycache__/test_xlcan_v020_probe.cpython-314.pyc
kernel/xlcan/test/__pycache__/xlcan_idle_flood.cpython-314.pyc
kernel/xlcan/test/__pycache__/xlcan_oracle.cpython-314.pyc
kernel/xlcan/test/__pycache__/xlcan_probe.cpython-314.pyc
kernel/xlcan/xlcan.ko
kernel/xlcan/xlcan.mod
kernel/xlcan/xlcan.mod.c
kernel/xlcan/xlcan.mod.o
kernel/xlcan/xlcan.o
lib/python/__pycache__/cancase_interface.cpython-314.pyc
lib/python/__pycache__/fwloader.cpython-314.pyc
lib/python/__pycache__/test_cancase_interface.cpython-314.pyc
lib/python/__pycache__/test_v019c_hardware.cpython-314.pyc
lib/python/__pycache__/test_v019c_hardware_attempt2.cpython-314.pyc
lib/python/__pycache__/test_v019c_soak.cpython-314.pyc
lib/python/__pycache__/test_v020_config1.cpython-314.pyc
lib/python/__pycache__/test_v020_linux_soak.cpython-314.pyc
lib/python/__pycache__/test_v020_peek_ack.cpython-314.pyc
lib/python/__pycache__/test_v021_err_led_all.cpython-314.pyc
lib/python/__pycache__/test_v021_err_led_blink_caninit.cpython-314.pyc
lib/python/__pycache__/test_v021_err_led_caninit.cpython-314.pyc
lib/python/__pycache__/test_v021_err_led_probe.cpython-314.pyc
lib/python/__pycache__/test_v021_err_led_static.cpython-314.pyc
lib/python/__pycache__/test_v021_hardware.cpython-314.pyc
lib/python/__pycache__/v019c_hardware.cpython-314.pyc
lib/python/__pycache__/v019c_hardware_attempt2.cpython-314.pyc
lib/python/__pycache__/v019c_soak.cpython-314.pyc
lib/python/__pycache__/v020_config1.cpython-314.pyc
lib/python/__pycache__/v020_linux_soak.cpython-314.pyc
lib/python/__pycache__/v020_peek_ack.cpython-314.pyc
lib/python/__pycache__/v021_err_led_all.cpython-314.pyc
lib/python/__pycache__/v021_err_led_blink_caninit.cpython-314.pyc
lib/python/__pycache__/v021_err_led_caninit.cpython-314.pyc
lib/python/__pycache__/v021_err_led_probe.cpython-314.pyc
lib/python/__pycache__/v021_err_led_static.cpython-314.pyc
lib/python/__pycache__/v021_hardware.cpython-314.pyc
```

## 11. Checkpoint — erst nach Prüfung weiter

Vor Phase B sind mindestens zu bestätigen:

1. `392cdfd`/Tree `c5add81e…` ist die verbindliche Release-Referenz.
2. Die 42 Dateien aus Abschnitt 5.1 und die 294 ignorierten Dateien aus Anhang B dürfen nicht in main landen; ihr Verbleib in der Projektakte ist zu klären.
3. Für die fünf Shared Files aus Abschnitt 5.2 ist festzulegen, ob auf den Release-Stand zurückgesetzt oder selektiv nur die Diagnose-Hunks entfernt werden.
4. Für die bereits tracked EP0-/Legacy-/Probe-Dateien aus Abschnitt 5.3 ist eine separate Entscheidung nötig.
5. Historische Logs/CSVs werden vor einer Löschung in der Projektakte außerhalb des Repos gesichert; fehlende `/tmp`-Dateien werden nicht als archiviert vorausgesetzt.
6. Erst danach dürfen `.gitignore`, Löschungen, Doku-Änderungen oder ein Main-Merge vorbereitet werden.

**Ende Phase A. Keine weiteren Änderungen ohne Checkpoint-Freigabe.**
