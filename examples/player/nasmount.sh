#!/bin/busybox sh
# nasmount.sh {start|stop|restart|status} — mount the NAS shares from /conf/ub820media.conf READ-ONLY at /tmp/nas/<share>
# via smbfs (SMB2/3 over FUSE; the kernel's own CIFS is SMB1-only). Idempotent. Log: /tmp/nasmount.log (no password).
BB=/bin/busybox; CONF=${UB820_CONF:-/conf/ub820media.conf}; BIN=${UB820_BIN:-/tmp}; ROOT=/tmp/nas; LOG=/tmp/nasmount.log
log(){ echo "$($BB date '+%H:%M:%S') $*" >> $LOG; }
shares(){ $BB sed -n 's/^NAS_SHARES=//p' "$CONF" 2>/dev/null | $BB tr -d '"' | $BB tail -n 1; }
mounted(){ $BB grep -q " $ROOT/$1 fuse" /proc/mounts; }
start(){
  [ -r "$CONF" ] || { echo "no $CONF"; return 1; }
  [ -x $BIN/smbfs ] || { echo "no $BIN/smbfs"; return 1; }
  rc=0
  for s in $(shares); do
    if mounted "$s"; then echo "$s: already mounted"; continue; fi
    $BB mkdir -p "$ROOT/$s"
    if $BB timeout 40 $BIN/smbfs -c "$CONF" "$s" "$ROOT/$s" 2>> /tmp/smbfs-$s.log; then echo "$s: mounted"; log "mounted $s"
    else echo "$s: FAILED (see /tmp/smbfs-$s.log)"; log "mount $s failed"; rc=1; fi
  done
  return $rc
}
stop(){
  for m in $($BB awk -v r="$ROOT/" 'index($2, r) == 1 && $3 == "fuse" {print $2}' /proc/mounts); do
    $BB umount "$m" 2>/dev/null || $BB umount -l "$m" 2>/dev/null; echo "unmounted $m"; log "unmounted $m"
  done
  i=0; while $BB pidof smbfs >/dev/null && [ $i -lt 10 ]; do $BB sleep 0.5; i=$((i+1)); done
  $BB pidof smbfs >/dev/null && $BB killall smbfs 2>/dev/null
  return 0
}
case "$1" in
  start) start;;
  stop) stop;;
  restart) stop; start;;
  status) for s in $(shares); do mounted "$s" && echo "$s: mounted" || echo "$s: not mounted"; done;;
  *) echo "usage: $0 {start|stop|restart|status}"; exit 2;;
esac
