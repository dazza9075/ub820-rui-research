#!/bin/busybox sh
# ub820boot.sh: boot auto-load of the native media player, no firmware flash needed (2026-11-29).
# Lives in /work/ub820media/ (internal jffs2, survives reboot) next to the bundle that `devdeploy.sh --persist` writes.
# Started detached from /conf/user-tweaks.sh, only when the flag /conf/ub820media.autoload exists.
# "Boot Without Patches" / auto-rollback skip user-tweaks, so they skip this too.
#  1. links every bundle file listed in MANIFEST ("md5  name") into /tmp, where ub820run.sh etc. expect them, after
#     checking its md5. 2026-11-30: links, not copies. A copy in tmpfs is pinned in RAM for good (no swap); a file run
#     from the flash bundle is ordinary page cache that the kernel drops when an app needs memory. Prime Video failed
#     with the ~23 MB of copies and played on a stock boot (findings/memory-footprint.md). devdeploy's X.new + mv
#     replaces a link with a RAM copy (rename never writes through a link), so dev pushes still work.
#     Back to copies: touch /conf/ub820media.copy
#  2. mounts the USB stick read-only at /tmp/usbro (waits up to 60 s for it to appear);
#  3. starts the LAN web remote (busybox httpd :8822);
#  4. waits for the network (up to 120 s), then mounts the NAS shares (nasmount.sh start; needs /conf/ub820media.conf).
# Turn off: rm /conf/ub820media.autoload. Re-run by hand at any time; it is idempotent. Log: /tmp/ub820boot.log
B=/sbin/busybox; [ -x $B ] || B=/bin/busybox
# v17 (2026-11-30): two sources. The /work bundle (devdeploy --persist, newer dev builds) wins when it has a MANIFEST;
# otherwise the read-only copy baked into the firmware image at /cfw/media (started from v13init step 5a).
S=/work/ub820media; [ -f $S/MANIFEST ] || S=/cfw/media; L=/tmp/ub820boot.log
exec >>$L 2>&1 </dev/null
echo "$($B date '+%F %T') ub820boot: start (pid $$, $0, source $S)"
# Our musl-built tools (ffmpeg) try the time64 syscall 403 first; this 4.4 kernel lacks it and, with exception-trace on,
# prints a register dump per attempt to the 115200-baud serial console (~90 ms each, IRQs off). Silence it.
echo 0 > /proc/sys/debug/exception-trace 2>/dev/null
# The console log level stays at the stock 7 (2026-11-30): with it at 1 (no serial output) Prime Video crashed at
# every play. Its vcavsrv releases the jukebox decoder (dd 5) and opens video (dd 9) back to back, and the ~9 ms each of
# its own avccdd error lines takes on the 115200-baud UART is what lets the release finish first. Proven A/B on one
# boot: 1 -> "Dd_Open busy dd_id=9 block=5" + crash, 7 -> clean open, plays (findings/memory-footprint.md).
[ -f /conf/ub820media.autoload ] || { echo "ub820boot: flag /conf/ub820media.autoload absent, nothing to do"; exit 0; }
[ -f $S/MANIFEST ] || { echo "ub820boot: no bundle at /work/ub820media or /cfw/media (run devdeploy.sh --persist)"; exit 1; }
P=/tmp/ub820boot.pid
if [ -f $P ] && $B kill -0 "$($B cat $P)" 2>/dev/null; then
  # 2026-11-30: the copy baked into the image (/cfw/media, v17b) starts first from v13init and lacks newer steps
  # (wifisteer, region). The /work copy therefore waits for it to finish and then runs; any other instance exits.
  if [ "$0" = /work/ub820media/ub820boot.sh ]; then
    o=$($B cat $P); echo "ub820boot: loader pid $o still running; waiting for it (max 180 s)"
    i=0; while [ $i -lt 180 ] && $B kill -0 "$o" 2>/dev/null; do $B sleep 1; i=$((i+1)); done
  else echo "ub820boot: already running, exit"; exit 0; fi
fi
echo $$ > $P; trap '$B rm -f $P' EXIT
$B mkdir -p /tmp/mediaweb/cgi-bin /tmp/usbro

n=0; k=0; bad=0; LINK=1; [ -f /conf/ub820media.copy ] && LINK=0
while read -r m f; do
  case "$f" in ""|*/*|.*) continue ;; esac               # bundle names are flat; never follow a path
  [ -f "$S/$f" ] || { echo "ub820boot: MISSING $f"; bad=$((bad+1)); continue; }
  d=/tmp/$f; [ "$f" = media.cgi ] && d=/tmp/mediaweb/cgi-bin/media
  if [ $LINK = 1 ]; then
    if [ -L "$d" ] && [ "$($B readlink "$d")" = "$S/$f" ]; then k=$((k+1)); continue; fi
    if [ "$($B nice -n 10 $B md5sum "$S/$f" | $B cut -d' ' -f1)" = "$m" ]; then
      $B rm -f "$d.new"; $B ln -s "$S/$f" "$d.new" && $B mv -f "$d.new" "$d" && n=$((n+1))
    else echo "ub820boot: BAD bundle file $f (md5 mismatch)"; bad=$((bad+1)); fi
    continue
  fi
  if [ -f "$d" ] && [ ! -L "$d" ] && [ "$($B md5sum "$d" | $B cut -d' ' -f1)" = "$m" ]; then k=$((k+1)); continue; fi
  $B rm -f "$d.new"
  if $B nice -n 10 $B cp "$S/$f" "$d.new" && [ "$($B md5sum "$d.new" | $B cut -d' ' -f1)" = "$m" ]; then
    $B chmod 755 "$d.new"; $B mv -f "$d.new" "$d"; n=$((n+1))
  else echo "ub820boot: BAD copy $f (md5 mismatch or copy failed)"; $B rm -f "$d.new"; bad=$((bad+1)); fi
done < $S/MANIFEST
echo "ub820boot: $([ $LINK = 1 ] && echo linked || echo copied) $n, already current $k, failed $bad"

# Wi-Fi steering (2026-11-29): the MT7668 never roams (DisRoaming 1) and can stick on a far node's 2.4 GHz radio;
# wifisteer moves it to the best 5 GHz node of the same SSID when idle. Off: touch /conf/ub820.nosteer
if [ -x /tmp/wifisteer ] && [ ! -f /conf/ub820.nosteer ]; then
  # region: /conf/ub820.wifi_country holds 2 letters (US = the driver's only entry with ch 149-165; see findings)
  WC=$($B head -c 2 /conf/ub820.wifi_country 2>/dev/null); case "$WC" in [A-Z0-9][A-Z0-9]) ;; *) WC= ;; esac
  # GB (2026-11-30): not in the kernel's built-in regdb; wifigb.sh patches the unused NZ slot into GB in RAM (byte-exact
  # checks, reboot undoes it) and serves a TxPwrLimit with a [GB] section. If it fails, fall back to US.
  if [ "$WC" = GB ]; then $B sh /tmp/wifigb.sh on >>/tmp/wifisteer.log 2>&1 || WC=US; fi
  $B pgrep -f "wifisteer daemon" >/dev/null || WS_COUNTRY=$WC $B setsid $B nohup /tmp/wifisteer daemon 60 </dev/null >>/tmp/wifisteer.log 2>&1 &
  echo "ub820boot: wifisteer daemon started (region ${WC:-not managed}; log /tmp/wifisteer.log)"
fi

# Netflix preload off (2026-12-01): netlwatch.sh stops the hidden instant-on Netflix (55-90 MB) after boot and after
# each power-on, through netlauncher's own suspend-disable. Keep the preload: touch /conf/ub820.netflix_preload
if [ -x /tmp/netlctl ] && [ -f /tmp/netlwatch.sh ] && [ ! -f /conf/ub820.netflix_preload ]; then
  $B pgrep -f "netlwatch.sh" >/dev/null || $B setsid $B nohup $B sh /tmp/netlwatch.sh </dev/null >/dev/null 2>&1 &
  echo "ub820boot: netlwatch started (Netflix preload off)"
fi

# Blu-ray region override (2026-12-12): RAM-only patched apl_bdv bind-mounted when /conf/ub820.bdregion = A|B|C
# (absent = the drive's region). wait-apply waits while a Blu-ray plays. Log /tmp/bdregion.log. findings/region-select.md
if [ -f /conf/ub820.bdregion ] && [ -f /tmp/bdregion.sh ]; then
  $B setsid $B nohup $B sh /tmp/bdregion.sh wait-apply </dev/null >>/tmp/bdregion.log 2>&1 &
  echo "ub820boot: Blu-ray region override $($B head -c 1 /conf/ub820.bdregion) (log /tmp/bdregion.log)"
fi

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
  i=0; while [ $i -lt 120 ] && ! { $B ifconfig eth1 2>/dev/null; $B ifconfig eth0 2>/dev/null; } | $B grep -q "inet addr:"; do $B sleep 2; i=$((i+2)); done
  $B sleep 3
  $B sh /tmp/nasmount.sh start; echo "ub820boot: nasmount rc=$? ($($B grep -c ' /tmp/nas/' /proc/mounts) shares mounted)"
else echo "ub820boot: no NAS config, skipped"; fi
echo "$($B date '+%F %T') ub820boot: done"
