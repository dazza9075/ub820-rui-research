#!/bin/bash
# ub820watch.sh: stream the UB820's health to the PC every 10 s, so a freeze leaves a trail (2026-11-30).
# One ssh connection runs a read-only loop on the player; nothing is written on the device. Reconnects when it drops.
# Log: ~/ub820-media/watch/ub820watch-YYYYMMDD.log. Stop: pkill -f ub820watch.sh
# Kernel messages: ub820klog.sh streams them live to watch/kmsg-YYYYMMDD.log (the old line-count diff here missed
# everything once the 16 KB kernel log was full, so it was removed 2026-11-30).
# Set UB820_HOST=<player-ip> and (optionally) UB820_KEY=<path to your ssh key>.
K="${UB820_KEY:+-i $UB820_KEY}"; D="root@${UB820_HOST:?set UB820_HOST=<player-ip>}"; L=$HOME/ub820-media/watch
LOOP='B=/sbin/busybox; i=0
while :; do
  set -- $(cat /proc/loadavg)
  m=$($B awk "/^(MemFree|MemAvailable|Cached|Slab|Shmem):/ {printf \"%s%s \", \$1, int(\$2/1024)}" /proc/meminfo)
  p=$($B pidof ub820play >/dev/null && $B sed -n "s/.*state=\\([a-z]*\\) pos=\\([0-9]*\\).* lead=\\([0-9.]*\\).*/play=\\1 pos=\\2 lead=\\3/p" /tmp/ub820play.status 2>/dev/null)
  echo "$($B date +%T) load $1 $2 $3 run $4 | ${m}MB | ${p:-idle}"
  if [ $((i % 6)) = 0 ]; then $B top -b -n 1 | $B sed -n "5,12p" | $B cut -c1-110 | $B sed "s/^/  top /"
    /tmp/wifisteer status 2>/dev/null | $B head -1 | $B sed "s/^/  wifi /"; fi
  i=$((i + 1)); $B sleep 10
done'
while :; do
  f=$L/ub820watch-$(date +%Y%m%d).log
  echo "== $(date '+%F %T') connect" >> $f
  printf '%s\n' "$LOOP" | ssh $K -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=2 $D /bin/busybox ash -s 2>&1 \
    | while IFS= read -r l; do printf '%s %s\n' "$(date +%T)" "$l" >> "$L/ub820watch-$(date +%Y%m%d).log"; done
  echo "== $(date '+%F %T') DISCONNECTED (player unreachable or rebooted)" >> $f
  sleep 20
done
