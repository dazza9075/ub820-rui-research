#!/bin/busybox sh
# ub820boot.sh: boot auto-load of the native media player, no firmware flash needed (2026-11-29).
# Lives in /work/ub820media/ (internal jffs2, survives reboot) next to the bundle that `devdeploy.sh --persist` writes.
# Started detached from /conf/user-tweaks.sh, only when the flag /conf/ub820media.autoload exists.
# "Boot Without Patches" / auto-rollback skip user-tweaks, so they skip this too.
#  1. copies every bundle file listed in MANIFEST ("md5  name") into /tmp, where ub820run.sh etc. expect them,
#     skipping files that already match and verifying each copy by md5;
#  2. mounts the USB stick read-only at /tmp/usbro (waits up to 60 s for it to appear);
#  3. starts the LAN web remote (busybox httpd :8822);
#  4. waits for the network (up to 120 s), then mounts the NAS shares (nasmount.sh start; needs /conf/ub820media.conf).
# Turn off: rm /conf/ub820media.autoload. Re-run by hand at any time; it is idempotent. Log: /tmp/ub820boot.log
B=/sbin/busybox; [ -x $B ] || B=/bin/busybox
S=/work/ub820media; L=/tmp/ub820boot.log
exec >>$L 2>&1 </dev/null
echo "$($B date '+%F %T') ub820boot: start (pid $$)"
[ -f /conf/ub820media.autoload ] || { echo "ub820boot: flag /conf/ub820media.autoload absent, nothing to do"; exit 0; }
[ -f $S/MANIFEST ] || { echo "ub820boot: no bundle at $S (run devdeploy.sh --persist)"; exit 1; }
P=/tmp/ub820boot.pid; [ -f $P ] && $B kill -0 "$($B cat $P)" 2>/dev/null && { echo "ub820boot: already running, exit"; exit 0; }
echo $$ > $P; trap '$B rm -f $P' EXIT
$B mkdir -p /tmp/mediaweb/cgi-bin /tmp/usbro

n=0; k=0; bad=0
while read -r m f; do
  case "$f" in ""|*/*|.*) continue ;; esac               # bundle names are flat; never follow a path
  [ -f "$S/$f" ] || { echo "ub820boot: MISSING $f"; bad=$((bad+1)); continue; }
  d=/tmp/$f; [ "$f" = media.cgi ] && d=/tmp/mediaweb/cgi-bin/media
  if [ -f "$d" ] && [ "$($B md5sum "$d" | $B cut -d' ' -f1)" = "$m" ]; then k=$((k+1)); continue; fi
  $B rm -f "$d.new"
  if $B nice -n 10 $B cp "$S/$f" "$d.new" && [ "$($B md5sum "$d.new" | $B cut -d' ' -f1)" = "$m" ]; then
    $B chmod 755 "$d.new"; $B mv -f "$d.new" "$d"; n=$((n+1))
  else echo "ub820boot: BAD copy $f (md5 mismatch or copy failed)"; $B rm -f "$d.new"; bad=$((bad+1)); fi
done < $S/MANIFEST
echo "ub820boot: copied $n, already current $k, failed $bad"

# web remote first: it does not depend on USB or the network being up
$B pgrep -f "httpd -p 8822" >/dev/null || $B httpd -p 8822 -h /tmp/mediaweb
echo "ub820boot: web remote :8822 $($B pgrep -f 'httpd -p 8822' >/dev/null && echo up || echo FAILED)"

# USB stick (read-only); optional
i=0; while [ $i -lt 60 ] && [ ! -b /dev/sda1 ]; do $B sleep 1; i=$((i+1)); done
if [ -b /dev/sda1 ]; then
  $B grep -q " /tmp/usbro " /proc/mounts || $B mount -o ro /dev/sda1 /tmp/usbro
  echo "ub820boot: USB $($B grep -q ' /tmp/usbro ' /proc/mounts && echo "mounted ro ($($B ls /tmp/usbro | $B wc -l) entries)" || echo 'mount FAILED')"
else echo "ub820boot: no USB stick"; fi

# NAS: wait for an IPv4 address, then mount the configured shares
if [ -r /conf/ub820media.conf ] && [ -x /tmp/nasmount.sh ]; then
  i=0; while [ $i -lt 120 ] && ! $B ifconfig eth1 2>/dev/null | $B grep -q "inet addr:"; do $B sleep 2; i=$((i+2)); done
  $B sleep 3
  $B sh /tmp/nasmount.sh start; echo "ub820boot: nasmount rc=$? ($($B grep -c ' /tmp/nas/' /proc/mounts) shares mounted)"
else echo "ub820boot: no NAS config, skipped"; fi
echo "$($B date '+%F %T') ub820boot: done"
