#!/bin/bash
# xlcan_smoketest.sh — staged D0–D2 setup (oracle checks D3/D4
# require line of sight to the oracle stick and are run manually, see README).
# Project discipline: ONE step per run, do not break anything.

set -u
cd "$(dirname "$0")/../.."

echo "== D0: Userspace-Protokollcheck (Treiber darf NICHT geladen sein) =="
if lsmod | grep -q '^xlcan '; then
    echo "xlcan ist geladen — erst: sudo rmmod xlcan"
    exit 1
fi
sudo python3 test/hardware/xlcan_probe.py || { echo "D0 ROT — Stop. Report schicken."; exit 1; }
echo "-- D0 ok. Fuer die volle D0-Kette (Bitrate/TX/RX) mit Orakel:"
echo "   sudo python3 test/hardware/xlcan_probe.py --bitrate 500000 --tx 't1234DEADBEEF' --rx 10"
echo
echo "== D1: Treiber bauen + laden =="
make || exit 1
sudo modprobe can 2>/dev/null
sudo rmmod xlcan 2>/dev/null
sudo insmod xlcan.ko || { echo "insmod fehlgeschlagen — dmesg pruefen."; exit 1; }
sleep 1
if ! ip link show can0 >/dev/null 2>&1; then
    echo "can0 fehlt — dmesg | tail pruefen (Bind-Gates: Config 2 + Ident)."
    exit 1
fi
dmesg | tail -5
echo "-- D1 ok (can0 existiert)."
echo
echo "== D2: Interface konfigurieren + starten =="
sudo ip link set can0 type can bitrate 500000 && \
    sudo ip link set can0 up && \
    ip -details -statistics link show can0 || {
    echo "D2 fehlgeschlagen — Bitrate/State pruefen."; exit 1; }
echo
echo "== D2 ok. Weiter VON HAND (Orakel noetig): =="
echo "   D3: candump can0          (Orakel-Stick sendet)"
echo "   D4: cansend can0 123#DEADBEEF   (Orakel-Stick auf Empfang)"
echo "   D5: ip -s link show can0"
