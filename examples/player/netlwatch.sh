#!/bin/busybox sh
# netlwatch.sh: keep the Netflix background preload off (2026-12-01, findings/netflix-preload.md).
# netlauncher starts apl_netflix hidden after boot and again after every power-on (apl_mgr re-sends the suspend
# enable), holding 55-90 MB that Prime Video, YouTube and our player need. While a hidden Netflix runs, this sends
# netlauncher its own NETFLIX_SUSPEND_DISABLE once (netlctl). netlauncher then stops it cleanly and, until the next
# power-on, also stops Netflix itself after you leave it. A Netflix you opened is never touched: netlctl's gate
# needs the hidden marker newer than the foreground one. NETFLIX still opens, from cold.
# Started by ub820boot.sh. Keep the preload: touch /conf/ub820.netflix_preload
B=/sbin/busybox; [ -x $B ] || B=/bin/busybox
export LD_LIBRARY_PATH=/usr/dtvrec/lib:/usr/lib:/lib
L=/tmp/netlwatch.log
while :; do
  if [ ! -f /conf/ub820.netflix_preload ] && [ -f /tmp/netl_nf_hidden ] && $B pidof apl_netflix >/dev/null; then
    if /tmp/netlctl > /tmp/netlwatch.last 2>&1; then echo "$($B date '+%F %T') hidden Netflix: suspend-disable sent" >> $L
    fi
    $B sleep 45
  fi
  $B sleep 15
done
