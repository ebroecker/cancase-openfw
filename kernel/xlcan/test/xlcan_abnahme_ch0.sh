#!/usr/bin/env bash
# xlcan_abnahme_ch0.sh — gebuendelte Hardware-Abnahme, NUR Kanal 0
# Stack: FW v0.16 (57632 B, md5 ac02af34f1e8a6b626d5484e5ec612ba) + xlcan v0.16
# Versions-Disziplin: FW-Ident v0.16, Config-Op 0x25; 0x22 ist reserviert
# und darf niemals als Host-Kommando gesendet werden.
# Branch feat/config-op-0x25 ab main 0ed7685.
# Hard-Gate: FW_MD5/FW_SIZE unten + Ident v0.16.
# Alles haengt am USB: CANcase XL (Loader laedt FW beim Replug aus
# /lib/firmware) + Orakel-Stick (seriell, S6 = 500 kbit/s).
# CH1 wird SEPARAT getestet (spaeter) — dieses Script fasst can1 nicht an.
#
# Aufruf:  ./xlcan_abnahme_ch0.sh            (alle Stufen, mit Rueckfragen)
#          ./xlcan_abnahme_ch0.sh --from 6   (ab Stufe 6 fortfahren)
#          ./xlcan_abnahme_ch0.sh --only "1 2 3" (nur diese Stufen, z.B. fuer
#                                            Re-Tests nach gruenen Stufen)
#          ORACLE_DEV=/dev/ttyUSB1 ./...     (Orakel-Port, Default ttyUSB0)
#          REPO=~/devel/cancase-openfw ./... (Repo-Pfad)
# Das Script laedt sich selbst per sudo hoch (env wird explizit
# durchgereicht, kein sudo -E noetig). Log+Rohdaten: /tmp/xlcan_abnahme_run_*/
set -u
REPO="${REPO:-$HOME/devel/cancase-openfw}"
TESTDIR="$REPO/kernel/xlcan/test"
ORACLE_DEV="${ORACLE_DEV:-/dev/ttyUSB0}"
# Review-Lauf gegen das versionierte Release-Binary. FW_BIN kann fuer einen
# alternativen, mit demselben Release-Pfad gebauten Image-Pfad ueberschrieben
# werden; das root-eigene Altbuild-Verzeichnis firmware/build wird nicht benutzt.
FW_BIN="${FW_BIN:-$REPO/kernel/xlcan/fw/cancase-openfw.bin}"
FW_MD5="ac02af34f1e8a6b626d5484e5ec612ba"
FW_SIZE=57632

# Root-Anhebung: env-Variable bewusst per 'sudo env' durchreichen
if [ "$(id -u)" != "0" ]; then
  exec sudo env REPO="$REPO" ORACLE_DEV="$ORACLE_DEV" FW_BIN="$FW_BIN" "$0" "$@"
fi

# Frisches Run-Verzeichnis (kein Kampf mit alten root-Dateien in /tmp)
RUN=$(mktemp -d /tmp/xlcan_abnahme_run.XXXXXX)
chmod 755 "$RUN"
LOG="$RUN/abnahme.log"
: > "$LOG"
# Altlasten aus abgebrochenen Laeufen entfernen (root kann das)
rm -rf /tmp/xlcan_abnahme_ch0.log /tmp/d3.candump /tmp/d4.out /tmp/err.candump \
       /tmp/lb.candump /tmp/lboff.candump /tmp/lo.out /tmp/ts.candump 2>/dev/null

C_G="\033[1;32m"; C_R="\033[1;31m"; C_Y="\033[1;33m"; C_B="\033[1;36m"; C_0="\033[0m"
PASS_N=0; FAIL_N=0

pass() { PASS_N=$((PASS_N+1)); local t="[PASS] $1"; echo -e "${C_G}${t}${C_0}"; echo "$t" >> "$LOG" 2>/dev/null || true; }
fail() { FAIL_N=$((FAIL_N+1)); local t="[FAIL] $1"; echo -e "${C_R}${t}${C_0}"; echo "$t" >> "$LOG" 2>/dev/null || true; }
warn() { local t="[WARN] $1"; echo -e "${C_Y}${t}${C_0}"; echo "$t" >> "$LOG" 2>/dev/null || true; }
stage() { local t="=== Stufe $1: $2 ==="; echo -e "\n${C_B}$t${C_0}"; echo "$t" >> "$LOG" 2>/dev/null || true; }
info() { echo "      $1"; echo "      $1" >> "$LOG" 2>/dev/null || true; }
ask() { read -r -p "      $1 [Enter=weiter] " a || true; }
run() { echo "      \$ $*" >> "$LOG" 2>/dev/null; "$@" >> "$LOG" 2>&1; }

# CAN-Controller-State, NICHT die Admin-Zeile "state UP":
# ip -details zeigt zuerst "... state UP ..." und spaeter "can state ERROR-ACTIVE".
can_state() {
  local s
  s=$(ip -details link show can0 2>/dev/null | grep -o 'can state [A-Z-]*' | /usr/bin/head -1 | awk '{print $3}')
  if [ -n "$s" ]; then echo "$s"; return; fi
  # Fallback (aelteres iproute2 ohne "can"-Praefix): LETZTE State-Angabe nehmen
  ip -details link show can0 2>/dev/null | grep -o 'state [A-Z-]*' | tail -1 | cut -d' ' -f2
}

# Hilfsfunktion: RX-Zeile aus "ip -s link" WERT-Zeile (nicht Header) lesen
# Header:  RX: bytes packets errors dropped missed mcast / Werte in der FOLGEZEILE
ipstat() { # $1 = Spalte (1=bytes 2=packets 3=errors 4=dropped 5=missed 6=mcast)
  ip -s link show can0 2>/dev/null | awk -v c="$1" '/RX:/{getline; print $c; exit}'
}

# Hilfsfunktion: candump-Zeilen zaehlen (grep -c druckt selbst "0" bei 0 Treffern!)
cdump_n() { local c; c=$(grep -c "$1" "$2" 2>/dev/null || true); echo "${c:-0}"; }

# Nur exakt ID+Payload zaehlen; Fremd-/Errorframes sind kein Echo.
frmn() { # $1 = CAN-ID, $2 = Payload kompakt hex, $3 = Datei
  awk -v id="$1" -v payload="$2" '
    {
      line = toupper($0)
      gsub(/[[:space:]]/, "", line)
      if (line ~ ("CAN0" toupper(id) "\\[[0-9]+\\]" toupper(payload) "$"))
        n++
    }
    END { print n + 0 }
  ' "$3"
}

# ---------------------------------------------------------------- Stufe 0
s0_prereq() {
  stage 0 "Voraussetzungen (FW-Datei, Modul bauen+signieren+laden, Replug)"
  local md5 sz
  [ -f "$FW_BIN" ] || { fail "FW-Bin fehlt: $FW_BIN"; return 1; }
  md5=$(md5sum "$FW_BIN" | cut -d' ' -f1)
  sz=$(stat -c%s "$FW_BIN")
  if [ "$md5" = "$FW_MD5" ] && [ "$sz" = "$FW_SIZE" ]; then
    pass "FW-Bin: $sz B, md5 $md5 (v0.16-Stand, feat/config-op-0x25)"
  else
    fail "FW-Bin stimmt NICHT: $sz B / $md5 (erwartet $FW_SIZE / $FW_MD5)"; return 1
  fi

  # Modul aus dem Repo bauen
  info "baue xlcan.ko im Repo (make clean + make) ..."
  if ! ( cd "$REPO/kernel/xlcan" && make clean >> "$LOG" 2>&1 && make >> "$LOG" 2>&1 ); then
    fail "Modul-Build fehlgeschlagen (Details: $LOG)"; return 1
  fi
  local KO="$REPO/kernel/xlcan/xlcan.ko"
  local ver; ver=$(modinfo -F version "$KO" 2>/dev/null || echo none)
  [ "$ver" = "0.16" ] || { fail "gebautes xlcan.ko hat Version '$ver', erwartet 0.16"; return 1; }
  pass "xlcan.ko gebaut, Version $ver"

  # Signierung: MOK liegt bewusst NICHT im Repo -> Ubuntu-MOK (bewiesener Ladepfad)
  local SIGN_FILE="/usr/src/linux-headers-$(uname -r)/scripts/sign-file"
  local UP="/var/lib/shim-signed/mok/MOK.priv" UD="/var/lib/shim-signed/mok/MOK.der"
  if modinfo "$KO" 2>/dev/null | grep -q "^sig"; then
    pass "xlcan.ko bereits signiert"
  elif [ -x "$SIGN_FILE" ] && [ -f "$UP" ] && [ -f "$UD" ]; then
    "$SIGN_FILE" sha256 "$UP" "$UD" "$KO" >> "$LOG" 2>&1
    if modinfo "$KO" 2>/dev/null | grep -q "^sig"; then
      pass "xlcan.ko mit Ubuntu-MOK signiert"
    else
      fail "Signierung fehlgeschlagen"; return 1
    fi
  else
    fail "Kein Ubuntu-MOK unter $UP — Modul bleibt unsigned"; return 1
  fi

  # altes Modul raus (0.1f-DKMS-Rest), neues rein
  run rmmod xlcan
  if insmod "$KO" >> "$LOG" 2>&1; then
    pass "xlcan v0.16 geladen (insmod)"
  else
    fail "insmod fehlgeschlagen (Signatur/Secure Boot? Details: $LOG)"; return 1
  fi

  cp "$FW_BIN" /lib/firmware/cancase-openfw.bin
  dmesg --clear
  echo -e "      ${C_Y}CANcase XL abziehen + wieder anstecken — Orakel-Stick (CH340/CH341) NICHT anfassen!${C_0}"
  ask "Replug erledigt?"
  # Bind-POLLEN statt fixem sleep: FW-Load kann laenger dauern / Enter zu frueh
  local bound=0 ident_ok=0 i
  for i in $(seq 1 30); do
    if dmesg | grep -Eq 'FW-Ident: openfw cancase-openfw v0\.16|FW v0\.16, 2 Kanaele, bin-TX' 2>/dev/null; then
      ident_ok=1
    fi
    if [ -e /sys/class/net/can0 ]; then bound=1; fi
    if [ "$bound" = "1" ] && [ "$ident_ok" = "1" ]; then break; fi
    sleep 1
  done
  if [ "$bound" != "1" ]; then
    fail "Kein Bind nach 30 s — Replug wirklich gemacht? (CANcase, NICHT Orakel-Stick)"; return 1
  fi
  if [ "$ident_ok" != "1" ]; then
    fail "can0 existiert, aber dmesg zeigt KEIN eindeutiges FW-Ident v0.16"; return 1
  fi
  pass "Bind: dmesg zeigt Ident v0.16"
  if [ ! -e /sys/class/net/can0 ]; then
    fail "can0 existiert nicht trotz Bind-Zeile"; return 1
  fi
  if dmesg | grep -Eqi "2 Kanaele|bin-TX"; then
    pass "Bind-Log: 2 Kanaele / bin-TX gemeldet"
  else
    warn "Bind-Log ohne '2 Kanaele'/'bin-TX'-Zeile (dmesg pruefen)"
  fi
}

# ---------------------------------------------------------------- Stufe 1
s1_up() {
  stage 1 "can0 hochfahren (500 kbit/s, Normal-Mode)"
  run ip link set can0 down
  # Listen-Only/Loopback persistieren ueber down/up: hier immer mit aus
  run ip link set can0 type can bitrate 500000 listen-only off loopback off
  run ip link set can0 up
  info "up loest 0x25-Re-Init aus; frische Diagnose nach >1,5 s bewerten"
  sleep 2
  local st; st=$(can_state)
  [ "$st" = "ERROR-ACTIVE" ] && pass "can0 up, state ERROR-ACTIVE" \
    || fail "can0 state '$st' (erwartet ERROR-ACTIVE)"
}

# ---------------------------------------------------------------- Stufe 2
s2_d3() {
  stage 2 "D3: Orakel sendet 50 Frames -> can0 empfaengt"
  ( timeout 40 candump -n 60 can0 > "$RUN/d3.candump" ) &
  local cp=$!
  sleep 1
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" --send 50 --interval 0.05 ) >> "$LOG" 2>&1
  wait $cp 2>/dev/null || true
  local n; n=$(cdump_n "^  can0" "$RUN/d3.candump")
  [ "$n" = "50" ] && pass "D3: 50/50 Frames empfangen" \
    || { [ "$n" -ge 45 ] 2>/dev/null && warn "D3: nur $n/50 (>=45, Toleranz)" || fail "D3: nur $n/50 Frames"; }
  # RX-Diagnose: wenn candump leer ist, zaehlt der Netdev-Counter mit (Pfad: FW->0x25->URB->netdev)
  info "RX-Diagnose: rx_packets=$(ipstat 2) rx_dropped=$(ipstat 4) rx_errors=$(ipstat 3) (Soll: packets=50, dropped=0)"
}

# ---------------------------------------------------------------- Stufe 3
s3_d4() {
  stage 3 "D4: cansend -> Orakel erwartet Frame"
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" \
      --expect "t1234DEADBEEF" ) > "$RUN/d4.out" 2>&1 &
  local opid=$!
  # TIMING-FIX: Der Orakel-Preflight dauert bis ~27 s (S6-Quirk!). Der
  # Frame darf erst gesendet werden, wenn das Orakel BEREIT ist — sonst
  # senden wir ins Leere, bevor die Stick-Preflights ueberhaupt laufen.
  local w
  for w in $(seq 1 40); do
    grep -q "Stick-Preflight GRUEN" "$RUN/d4.out" 2>/dev/null && break
    sleep 1
  done
  if grep -q "Stick-Preflight GRUEN" "$RUN/d4.out" 2>/dev/null; then
    pass "Orakel bereit (Preflight GRUEN nach ${w} s)"
  else
    warn "Orakel-Preflight nach ${w} s nicht gruen — TX trotzdem probieren"
  fi
  sleep 1
  run cansend can0 123#DEADBEEF
  wait $opid
  # ECHTES Urteil: "ORAKEL-URTEIL: GRUEN (Treffer=1, ..." — NICHT das Preflight-GRUEN!
  if grep -q "ORAKEL-URTEIL: GRUEN (Treffer=1" "$RUN/d4.out"; then
    pass "D4: Orakel-Urteil GRUEN, Treffer=1"
  else
    fail "D4: kein echtes GRUEN-Urteil (d4.out: $(wc -c < "$RUN/d4.out" 2>/dev/null || echo '?') Bytes):"
    sed 's/^/        /' "$RUN/d4.out" 2>/dev/null | head -20
  fi
}

# ---------------------------------------------------------------- Stufe 4
s4_d5() {
  stage 4 "D5 dicht: 500 Frames @ 200 fps"
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" --send 500 --interval 0.005 ) >> "$LOG" 2>&1
  local rx drops errs
  rx=$(ipstat 2)
  drops=$(ipstat 4)
  errs=$(ipstat 3)
  info "rx_packets=$rx rx_dropped=$drops rx_errors=$errs"
  [ "${drops:-99}" -le 1 ] && pass "D5 dicht: dropped=$drops" || fail "D5 dicht: dropped=$drops Frames verloren"
}

# ---------------------------------------------------------------- Stufe 5
s5_details() {
  stage 5 "ip -details: frische berr-Counter + State nach 0x25-Re-Init"
  local out berr
  out=$(ip -details link show can0)
  berr=$(echo "$out" | grep -o 'berr-counter tx [0-9]* rx [0-9]*' | head -1)
  if [ "$berr" = "berr-counter tx 0 rx 0" ]; then
    pass "berr nach 0x25-Re-Init und Verkehr frisch/sauber: $berr"
  else
    fail "berr fehlt oder unerwartet: ${berr:-ENODATA} (erwartet tx 0 rx 0)"
  fi
  [ "$(can_state)" = "ERROR-ACTIVE" ] && pass "State ERROR-ACTIVE" || fail "State nicht ERROR-ACTIVE"
}

# ---------------------------------------------------------------- Stufe 6
s6_busoff() {
  stage 6 "Bus-Off-Induktion + manueller restart (Policy NOTIFY)"
  # EXPLIZITER NORMAL-MODE-RESET: LISTEN-ONLY und LOOPBACK sind CTRLMODE-
  # Flags, die UEBER down/up PERSISTIEREN (Mainline: priv->ctrlmode wird
  # bei jedem do_set_mode erneut angewendet, nicht geloescht!). Ein blosser
  # bitrate-Reset hebt sie NICHT an. Listen-Only unterdrueckt cansend mit
  # EACCES und macht Bus-Off UNERREICHBAR (SJA sendet dann nie).
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 listen-only off loopback off
  run ip link set can0 up
  # Modus-Beweis: ip -details zeigt aktive Ctrmode-Flags in [] an
  local flags; flags=$(ip -details link show can0 2>/dev/null | grep -o '\[[^]]*\]' | tr -d '\n')
  if echo "$flags" | grep -qE 'listen-only|loopback'; then
    fail "Normal-Mode-Reset unvollstaendig — Flags noch aktiv: $flags"
    return 1
  else
    pass "Normal-Mode bewiesen: keine listen-only/loopback Flags ($flags)"
  fi
  echo -e "      ${C_Y}CAN-Kabel zum Orakel JETZT ABZIEHEN${C_0}"
  ask "Kabel ab?"
  local i st t0 tec txv
  t0=$SECONDS
  # SPEC-KORREKTUR (Beweis 2026-12-22, FW v0.9): Ein Lone-Node OHNE ACK
  # erreicht NUR ERROR-PASSIVE (TEC saturiert bei 128, weil ACK-Fehler
  # in Error-Passive den TEC nicht mehr erhoehen — CAN-2.0-Lone-Node-
  # Schutz). BUS-OFF ist via Kabel-ab damit UNERREICHBAR und KEIN
  # FEHLER. Erwartung: ERROR-PASSIVE mit berr tx >= 128.
  # BUS-OFF-Test mit dominanter Stoerung (CAN_H<->GND kurz) = separat.
  while [ $((SECONDS-t0)) -lt 20 ]; do
    for i in $(seq 1 30); do run cansend can0 123#AA; done
    sleep 1
    st=$(can_state)
    tec=$(ip -details link show can0 2>/dev/null | grep -o 'berr-counter tx [0-9]* rx [0-9]*' | head -1)
    info "Induktion: state=$st $tec (t=$((SECONDS-t0))s)"
    txv=$(echo "$tec" | awk '{print $3}')
    if [ "$st" = "ERROR-PASSIVE" ] && [ "${txv:-0}" -ge 128 ] 2>/dev/null; then break; fi
  done
  st=$(can_state)
  txv=$(ip -details link show can0 2>/dev/null | grep -o 'berr-counter tx [0-9]*' | awk '{print $3}')
  if [ "$st" = "ERROR-PASSIVE" ] && [ "${txv:-0}" -ge 128 ] 2>/dev/null; then
    pass "ERROR-PASSIVE erreicht (TEC=$txv, Spec-Saettigung — Bus-Off via Kabel-ab korrekt unerreichbar)"
  else
    fail "kein ERROR-PASSIVE nach 20 s (state $st, TEC=${txv:-?}) — TEC-Verlauf oben pruefen"
  fi
  # Wiederherstellung: Re-Init per down/up (sja_full_init nullt TEC+REC)
  run ip link set can0 down
  run ip link set can0 up
  sleep 2
  [ "$(can_state)" = "ERROR-ACTIVE" ] && pass "Re-Init (down/up): zurueck in ERROR-ACTIVE (TEC/REC genullt)" \
    || fail "down/up brachte kein ERROR-ACTIVE ($(can_state))"
  warn "Bus-Off-Policy (NOTIFY) und Auto-Recovery sind NUR mit dominanter Stoerung pruefbar (separater manueller Test: CAN_H<->GND kurz oder H<->L bruecken)"
}

# ---------------------------------------------------------------- Stufe 7
s7_restart_ms() {
  stage 7 "Auto-Recovery mit restart-ms 100"
  # WICHTIG: IFLA_CAN_RESTART_MS ist bei laufendem Interface -EBUSY (Mainline-Regel)
  # -> restart-ms NUR bei can0 DOWN setzen, dann hochfahren
  # Listen-Only/Loopback persistieren ueber down/up (siehe Stufe 6): mit aus
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 listen-only off loopback off
  run ip link set can0 type can restart-ms 100
  if ip -details link show can0 2>/dev/null | grep -q "restart-ms 100"; then
    pass "restart-ms 100 gesetzt (bei DOWN)"
  else
    fail "restart-ms 100 nicht uebernommen (bei DOWN gesetzt)"
  fi
  run ip link set can0 up
  local i st tec txv
  # SPEC-KORREKTUR wie Stufe 6: Lone-Node erreicht nur ERROR-PASSIVE.
  # restart-ms wirkt nur auf BUS-OFF → Auto-Recovery ist OHNE
  # dominante Stoerung nicht pruefbar (Hinweis, kein FAIL).
  for i in $(seq 1 60); do run cansend can0 123#AA; done
  sleep 2
  st=$(can_state)
  txv=$(ip -details link show can0 2>/dev/null | grep -o 'berr-counter tx [0-9]*' | awk '{print $3}')
  [ "$st" = "ERROR-PASSIVE" ] && pass "erneut ERROR-PASSIVE induziert (TEC=${txv:-?})" \
    || fail "kein ERROR-PASSIVE (state $st, TEC=${txv:-?})"
  warn "Auto-Recovery (restart-ms) wirkt nur auf BUS-OFF — Check mit dominanter Stoerung separat"
  sleep 2
  run ip link set can0 down
  run ip link set can0 up
  sleep 2
  [ "$(can_state)" = "ERROR-ACTIVE" ] && pass "Re-Init: Normalbetrieb wiederhergestellt" \
    || fail "kein ERROR-ACTIVE nach down/up ($(can_state))"
  run ip link set can0 down
  run ip link set can0 type can restart-ms 0
  run ip link set can0 up
  echo -e "      ${C_Y}CAN-Kabel JETZT WIEDER ANSTECKEN${C_0}"
  ask "Kabel dran?"
  sleep 1
  run ip link set can0 type can restart
  sleep 2
  [ "$(can_state)" = "ERROR-ACTIVE" ] && pass "Normalbetrieb wiederhergestellt" || warn "state $(can_state)"
}

# ---------------------------------------------------------------- Stufe 8
s8_errframes() {
  stage 8 "Error-Frames (CAN_ERR_*) bei Stoerung"
  echo -e "      ${C_Y}CAN-Kabel JETZT ABZIEHEN (wird fuer Stoerungen gebraucht)${C_0}"
  ask "Kabel ab?"
  ( timeout 15 candump -n 200 'can0,0:0,#FFFFFFFF' > "$RUN/err.candump" ) &
  local cp=$!
  sleep 1
  local i; for i in $(seq 1 10); do run cansend can0 123#AA; sleep 0.2; done
  wait $cp 2>/dev/null || true
  local n; n=$(cdump_n "^  can0" "$RUN/err.candump")
  [ "$n" -ge 1 ] && pass "Error-Frames sichtbar: $n Treffer" \
    || fail "keine Error-Frames im candump (Filter ,#FFFFFFFF)"
  run ip link set can0 type can restart; sleep 1
  echo -e "      ${C_Y}CAN-Kabel JETZT ENDGUELTIG ANSTECKEN${C_0}"
  ask "Kabel dran?"
}

# ---------------------------------------------------------------- Stufe 9
s9_loopback() {
  # Beweis 2026-12-26, Phasen 1/3 und V1/V2: Kernel-Local-Loopback ist
  # immer aktiv; die FW liefert nur bei HW-Loopback ON ein zusaetzliches Echo.
  stage 9 "Loopback: ON=2x (Kernel+FW), OFF=1x (nur Kernel)"
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 loopback on
  run ip link set can0 up
  ( timeout 6 candump -n 5 can0 > "$RUN/lb.candump" ) &
  local cp=$!
  sleep 1
  run cansend can0 321#11223344
  wait $cp 2>/dev/null || true
  local n; n=$(frmn 321 11223344 "$RUN/lb.candump")
  if [ "$n" = "2" ]; then
    pass "Loopback ON: genau 2x (Kernel-Echo + FW-HW-Echo)"
  else
    fail "Loopback ON: $n Frames statt 2 (Kernel-Echo + FW-HW-Echo)"
  fi
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 loopback off
  run ip link set can0 up
  ( timeout 6 candump -n 5 can0 > "$RUN/lboff.candump" ) &
  local c2=$!
  sleep 1
  run cansend can0 321#55667788
  wait $c2 2>/dev/null || true
  n=$(frmn 321 55667788 "$RUN/lboff.candump")
  if [ "$n" = "1" ]; then
    pass "Loopback OFF: genau 1x (nur Kernel-Local-Loopback)"
  else
    fail "Loopback OFF: $n Frames statt 1 (nur Kernel-Echo) — gefangene Zeilen:"
    sed 's/^/        /' "$RUN/lboff.candump" 2>/dev/null | head -5
  fi
}

# ---------------------------------------------------------------- Stufe 10
s10_listenonly() {
  stage 10 "Listen-Only: empfangen ja, senden nein"
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 listen-only on
  run ip link set can0 up
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" --send 30 --interval 0.05 ) >> "$LOG" 2>&1
  local base_rx; base_rx=$(ipstat 2)
  info "rx_packets=$base_rx"
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" --listen 5 ) > "$RUN/lo.out" 2>&1 &
  local opid=$!
  run cansend can0 456#CAFE
  wait $opid
  if grep -q "456" "$RUN/lo.out"; then
    fail "Listen-Only: Frame IST gesendet worden (456... im Orakel!)"
  else
    pass "Listen-Only: Senden unterdrueckt (kein 456#CAFE im Orakel)"
  fi
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 listen-only off
  run ip link set can0 up
}

# ---------------------------------------------------------------- Stufe 11
s11_3samples() {
  stage 11 "Triple-Sampling: 500k ok, 1M abgelehnt"
  run ip link set can0 down
  run ip link set can0 type can bitrate 500000 triple-sampling on
  run ip link set can0 up
  sleep 2
  [ "$(can_state)" = "ERROR-ACTIVE" ] && pass "3-Samples @ 500k: akzeptiert + aktiv" \
    || fail "3-Samples @ 500k abgelehnt/kein ACTIVE ($(can_state))"
  run ip link set can0 down
  if ip link set can0 type can bitrate 1000000 triple-sampling on 2>> "$LOG"; then
    fail "3-Samples @ 1M wurde AKZEPTIERT (Soll: -EOPNOTSUPP)"
  else
    pass "3-Samples @ 1M korrekt abgelehnt"
  fi
  run ip link set can0 type can bitrate 500000
  run ip link set can0 up
}

# ---------------------------------------------------------------- Stufe 12
s12_ts() {
  stage 12 "RX-Zeitstempel (ltick-Korrelation) + URB-Zaehler"
  ( timeout 45 candump -t d -n 60 can0 > "$RUN/ts.candump" ) &
  local cp=$!
  sleep 1
  ( cd "$TESTDIR" && python3 xlcan_oracle.py --port "$ORACLE_DEV" --send 30 --interval 0.02 ) >> "$LOG" 2>&1
  wait $cp 2>/dev/null || true
  local n; n=$(cdump_n '^ *(' "$RUN/ts.candump")
  [ "$n" -ge 25 ] && pass "Zeitstempel-Test: $n Frames mit Delta-Timestamps" \
    || warn "Zeitstempel-Test: nur $n Zeilen ($RUN/ts.candump ansehen: Monotonie + Burstaufloesung)"
  echo 'module xlcan +p' > /sys/kernel/debug/dynamic_debug/control 2>/dev/null
  sleep 2
  if dmesg | grep -q "rx_urb submitted="; then
    pass "URB-Zaehler im dmesg: $(dmesg | grep 'rx_urb submitted=' | tail -1 | sed 's/.*rx_urb/rx_urb/')"
  else
    warn "dev_dbg 'rx_urb submitted' nicht sichtbar (dynamic debug?)"
  fi
  local fc; fc=$(dmesg | grep -c "unbekanntem ch=" || true)
  [ "${fc:-0}" = "0" ] && pass "fremde-ch-Zaehler: 0 (sauberes Kanal-Routing)" \
    || warn "fremde-ch-Warnungen im dmesg ($fc)"
}

# ---------------------------------------------------------------- Stufe 13
s13_config_op() {
  stage 13 "Config-Op 0x25: Monitor + 3x 250000 bit/s mit 0x33-Lebensbeweis"
  local out rc i
  run ip link set can0 down

  # LETZTE Stufe: die Probe detacht den Kernel-Treiber. FW-Size und MD5
  # wurden bereits in Stufe 0 gegen die Release-Pins geprueft.
  out=$(cd "$TESTDIR" && python3 xlcan_probe.py --monitor 2 2>&1)
  rc=$?
  echo "$out" >> "$LOG"
  echo "$out" | tail -20
  if [ "$rc" -eq 0 ] && echo "$out" | grep -q "Ident: openfw cancase-openfw v0.16"; then
    pass "Probe-Monitor: Ident v0.16 (FW-Size/MD5 in Stufe 0 gruen)"
  else
    fail "Probe-Monitor ROT (rc=$rc, Ident v0.16 fehlt oder Transportfehler)"
    return 1
  fi

  # Kein Stromzyklus und kein Replug zwischen diesen drei Durchlaeufen.
  for i in 1 2 3; do
    info "0x25-Durchlauf $i/3: bitrate=250000, danach 0x33"
    out=$(cd "$TESTDIR" && python3 xlcan_probe.py --bitrate 250000 2>&1)
    rc=$?
    echo "$out" >> "$LOG"
    echo "$out" | tail -20
    if [ "$rc" -eq 0 ] &&
       echo "$out" | grep -q "op 0x25 bitrate=250000 listen=0: GRUEN" &&
       echo "$out" | grep -q "op 0x33 nach 0x25: GRUEN"; then
      pass "0x25 Durchlauf $i: r[16]=0 und 0x33 danach GRUEN"
    else
      fail "0x25 Durchlauf $i ROT (rc=$rc; Config- oder 0x33-Nachcheck fehlgeschlagen)"
      return 1
    fi
  done
  warn "Die Probe hat den Kernel-Treiber detacht — fuer weitere Netdev-Tests: Replug oder rmmod xlcan + insmod"
}

# ---------------------------------------------------------------- main
FROM=0
ONLY=""
while [ $# -gt 0 ]; do
  case "$1" in
    --from) FROM="$2"; shift 2 ;;
    --only) ONLY="$2"; shift 2 ;;   # z.B. --only "1 2 3" (Stufen-Nummern)
    *) shift ;;
  esac
done

STAGES=(s0_prereq s1_up s2_d3 s3_d4 s4_d5 s5_details s6_busoff s7_restart_ms s8_errframes s9_loopback s10_listenonly s11_3samples s12_ts s13_config_op)

echo -e "${C_B}xlcan-Abnahme CH0 — FW v0.16 + xlcan v0.16${C_0}"
echo "      Repo: $REPO | Orakel: $ORACLE_DEV"
echo "      Log: $LOG | Rohdaten: $RUN/"
[ -n "$ONLY" ] && echo "      Nur Stufen: $ONLY"

for i in "${!STAGES[@]}"; do
  # Stufen-Nummerierung = GEDRUCKTE Nummern (0-13): --only 6 meint
  # wirklich Stufe 6 (s6_busoff). Vorher zaehlte das Script 1-basiert
  # (1 = Stufe 0) — off-by-one gegenueber der Ausgabe!
  n=$i
  [ "$n" -lt "$FROM" ] && continue
  if [ -n "$ONLY" ]; then
    case " $ONLY " in *" $n "*) ;; *) continue ;; esac
  fi
  if ! "${STAGES[$i]}"; then
    # PROZESS-REGEL: Stufe 0 = Voraussetzungen (FW-MD5, Modul, Bind).
    # Ohne sie ist JEDE folgende Stufe wertlos (v0.8-Doppelblindflug
    # 22:49 + 23:03: Script lief trotz FW-MD5-FAIL weiter!).
    if [ "$n" = "0" ]; then
      echo -e "${C_R}ABBRUCH: Stufe 0 (Voraussetzungen) fehlgeschlagen — FW/Modul pruefen, NICHT fortfahren.${C_0}"
      exit 1
    fi
    echo -e "${C_Y}WARNUNG: Stufe $n endete mit FAIL — Fortsetzung, aber Verdict dieser Stufe ist ROT.${C_0}"
  fi
done

echo -e "\n${C_B}================ ERGEBNIS ================${C_0}"
echo -e "  PASS: ${C_G}$PASS_N${C_0}   FAIL: ${C_R}$FAIL_N${C_0}"
echo "  Details: $LOG | Rohdaten: $RUN/"
if [ "$FAIL_N" = "0" ]; then
  echo -e "${C_G}CH0-ABNAHME GRUEN${C_0}"
  exit 0
else
  echo -e "${C_R}CH0-ABNAHME MIT FEHLERN${C_0}"
  exit 1
fi
