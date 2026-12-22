#!/bin/bash
# sign-module.sh — Secure-Boot-Signierung für xlcan.ko (Ubuntu-Standardweg).
#
# Symptom ohne Signierung: insmod meldet
#   "ERROR: could not insert module xlcan.ko: Key was rejected by service"
# Ursache: Secure Boot aktiv → der Kernel lädt nur Module, deren
# Signatur von einem Schlüssel im UEFI db / MOK beglaubigt ist.
#
# EINMALIG (Key erzeugen + enrollieren):
#   ./sign-module.sh init
#     → erzeugt MOK.priv/MOK.der (nicht committen, privat behalten)
#   sudo mokutil --import MOK.der
#     → Passwort wählen, NEUSTART: im blauen "Perform MOK management"-
#       Menü: Enroll MOK → Continue → Passwort eingeben.
#   Danach: make (Makefile signiert xlcan.ko automatisch) und insmod.
#
# Status prüfen:
#   mokutil --sb-state                 # SecureBoot enabled?
#   mokutil --test-key MOK.der         # bereits enrolliert?
#   sudo dmesg | grep -i "module verification"
set -e
cd "$(dirname "$0")"

case "${1:-help}" in
use-ubuntu)
	# Abkuerzer OHNE Reboot: Ubuntu pflegt selbst einen MOK in
	# /var/lib/shim-signed/mok/ (von update-secureboot-policy, z. B.
	# beim VirtualBox-Install angelegt und bereits enrolliert —
	# genau damit laden die vbox-Module). Verlinke ihn hierher,
	# dann signiert `sudo make` mit einem ALREADY-ENROLLED Key.
	sudo ln -sf /var/lib/shim-signed/mok/MOK.priv MOK.priv
	sudo ln -sf /var/lib/shim-signed/mok/MOK.der MOK.der
	echo "OK: Symlinks auf den Ubuntu-MOK (enrolliert) gesetzt."
	echo "Weiter: sudo make && sudo insmod xlcan.ko"
	;;
init)
	if [ -f MOK.priv ] || [ -f MOK.der ]; then
		echo "MOK.priv/MOK.der existieren bereits - nichts getan."
		exit 0
	fi
	openssl req -new -x509 -newkey rsa:2048 -sha256 -days 3650 -nodes \
		-keyout MOK.priv -outform DER -out MOK.der \
		-subj "/CN=xlcan module signing/"
	chmod 600 MOK.priv
	echo "OK: MOK.priv/MOK.der erzeugt. Jetzt enrollieren:"
	echo "  sudo mokutil --import MOK.der   (Passwort merken, Reboot, im MOK-Menü enrollen)"
	;;
sign)
	SCRIPTS=/lib/modules/$(uname -r)/build/scripts/sign-file
	if [ ! -f MOK.priv ] || [ ! -f MOK.der ]; then
		echo "MOK fehlt - erst: ./sign-module.sh init" >&2
		exit 1
	fi
	"$SCRIPTS" sha256 MOK.priv MOK.der xlcan.ko
	echo "OK: xlcan.ko signiert (Enrollment vorausgesetzt: insmod geht jetzt)."
	;;
enroll)
	exec sudo mokutil --import MOK.der
	;;
status)
	mokutil --sb-state || true
	mokutil --test-key MOK.der || true
	;;
*)
	grep '^#' "$0" | sed -n '3,20p'
	;;
esac
