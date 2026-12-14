#!/bin/busybox sh
# Install libeslfix for BD external subtitles (sub/sub.srt) until the next reboot.
# Run as root from the folder that holds libeslfix.so, with no disc playing:
#   /bin/busybox sh eslfix-install.sh
# Undo: eslfix-uninstall.sh, or reboot (everything lives in /tmp and in bind mounts).
B=/bin/busybox; [ -x "$B" ] || B=$(command -v busybox)
[ -x "$B" ] || { echo "eslfix: busybox not found"; exit 1; }
D=/tmp/eslfix
HERE=$($B dirname "$0")
T=$($B readlink -f /usr/dtvrec/bin/apl_meda_bdplay)
[ -f "$T" ] || { echo "eslfix: apl_meda_bdplay not found"; exit 1; }
[ -f "$HERE/libeslfix.so" ] || { echo "eslfix: libeslfix.so not next to this script"; exit 1; }
[ -z "$($B pidof apl_meda_bdplay)" ] || { echo "eslfix: a disc is playing, stop it first"; exit 1; }
if $B grep -q " $T " /proc/mounts; then echo "eslfix: already installed (or $T is already covered by a mount)"; exit 1; fi
$B mkdir -p $D/real || exit 1
$B cp "$HERE/libeslfix.so" $D/libeslfix.so && $B chmod 755 $D/libeslfix.so || exit 1
printf '#!%s ash\nexport LD_PRELOAD=%s/libeslfix.so${LD_PRELOAD:+:$LD_PRELOAD}\nexec %s/real/apl_meda_bdplay "$@"\n' "$B" "$D" "$D" > $D/wrap.sh
$B chmod 755 $D/wrap.sh
: > $D/real/apl_meda_bdplay
$B mount --bind "$T" $D/real/apl_meda_bdplay || { echo "eslfix: bind of the real binary failed"; exit 1; }
if ! $B mount --bind $D/wrap.sh "$T"; then
  $B umount $D/real/apl_meda_bdplay; echo "eslfix: bind of the wrapper failed, nothing changed"; exit 1
fi
: > /tmp/eslfix.log
echo "eslfix: installed over $T (log: /tmp/eslfix.log). Start a disc; it lasts until reboot."
