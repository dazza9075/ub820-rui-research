#!/bin/busybox sh
# Remove libeslfix (undoes eslfix-install.sh). Run as root with no disc playing:
#   /bin/busybox sh eslfix-uninstall.sh
B=/bin/busybox; [ -x "$B" ] || B=$(command -v busybox)
[ -x "$B" ] || { echo "eslfix: busybox not found"; exit 1; }
D=/tmp/eslfix
T=$($B readlink -f /usr/dtvrec/bin/apl_meda_bdplay)
[ -z "$($B pidof apl_meda_bdplay)" ] || { echo "eslfix: a disc is playing, stop it first"; exit 1; }
$B grep -q " $T " /proc/mounts && { $B umount "$T" || { echo "eslfix: could not unmount the wrapper"; exit 1; }; }
$B grep -q " $D/real/apl_meda_bdplay " /proc/mounts && { $B umount $D/real/apl_meda_bdplay || { echo "eslfix: could not unmount $D/real"; exit 1; }; }
$B rm -r $D 2>/dev/null
echo "eslfix: removed"
