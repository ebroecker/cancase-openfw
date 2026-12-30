#!/bin/bash
# sign-module.sh — Secure Boot signing for xlcan.ko (standard Ubuntu method).
#
# Symptom without signing: insmod reports
#   "ERROR: could not insert module xlcan.ko: Key was rejected by service"
# Cause: Secure Boot is enabled → the kernel loads only modules whose
# signature is certified by a key in the UEFI db / MOK.
#
# ONE-TIME (create key + enroll it):
#   ./sign-module.sh init
#     → creates MOK.priv/MOK.der (do not commit, keep private)
#   sudo mokutil --import MOK.der
#     → choose a password, REBOOT: in the blue "Perform MOK management"-
#       menu: Enroll MOK → Continue → enter the password.
#   Afterwards: make (Makefile signs xlcan.ko automatically) and insmod.
#
# Check status:
#   mokutil --sb-state                 # SecureBoot enabled?
#   mokutil --test-key MOK.der         # already enrolled?
#   sudo dmesg | grep -i "module verification"
set -e
cd "$(dirname "$0")"

case "${1:-help}" in
use-ubuntu)
	# Shortcut WITHOUT reboot: Ubuntu maintains its own MOK in
	# /var/lib/shim-signed/mok/ (created by update-secureboot-policy, e.g.
	# during VirtualBox installation and already enrolled —
	# this is exactly what allows the vbox modules to load). Link it here,
	# then `sudo make` signs with an ALREADY-ENROLLED key.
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
