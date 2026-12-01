#!/bin/bash
# kdiag.sh: poke at the UB820's kernel from the PC (2026-11-30). Read-only, light: safe during playback.
#   log [N]       last N lines (default 40) of the live kernel log stream (ub820klog.sh)
#   follow        follow the live stream (Ctrl-C to stop)
#   blocked       SysRq-W: kernel stack of every task in uninterruptible sleep (D)
#   mem           SysRq-M: the kernel's memory report (zones, free lists, swap) + /proc/meminfo
#   timers        SysRq-Q: per-CPU hrtimers and clock event devices
#   ps            every task and thread: state, CPU, kernel function it waits in (wchan), name
#   cpu [S]       busiest threads over S seconds (default 5), kernel threads included, per-thread CPU %
#   irq [S]       interrupts per second over S seconds (default 5), busiest first
#   modules       loaded kernel modules
# SysRq output goes into the kernel log (16 KB) and the stream; it is printed here too. Only the read-only SysRq
# reports above are offered (never reboot/kill/sync/crash keys). The serial console stays at the stock level 7 (a
# quieter console exposed a decoder race that crashed Prime Video), so a big report (mem, blocked) also goes out on
# the 115200-baud UART and can stall the CPUs for a second or two: don't run those during playback.
# Set UB820_HOST=<player-ip> and (optionally) UB820_KEY=<path to your ssh key>.
K="${UB820_KEY:+-i $UB820_KEY}"; D="root@${UB820_HOST:?set UB820_HOST=<player-ip>}"; L=$HOME/ub820-media/watch
run(){ ssh $K -o ConnectTimeout=10 -o BatchMode=yes $D /bin/busybox ash -s; }
sysrq(){ # $1 = key, $2 = label
  printf 'B=/sbin/busybox; m="kdiag-$$-$($B cut -d" " -f1 /proc/uptime)"
echo "kdiag: $m %s" > /dev/kmsg; echo %s > /proc/sysrq-trigger; $B sleep 1
$B dmesg | $B sed -n "/kdiag: $m/,\\$p" | $B sed 1d\n' "$2" "$1" | run; }
case "$1" in
  log)     tail -n "${2:-40}" "$L/kmsg-$(date +%Y%m%d).log" ;;
  follow)  tail -n 20 -F "$L/kmsg-$(date +%Y%m%d).log" ;;
  blocked) sysrq w blocked ;;
  mem)     sysrq m mem; printf 'cat /proc/meminfo\n' | run ;;
  timers)  sysrq q timers ;;
  ps) printf '%s\n' 'B=/sbin/busybox
for t in /proc/[0-9]*/task/[0-9]*; do [ -r $t/stat ] || continue
  s=$($B cat $t/stat 2>/dev/null) || continue; w=$($B cat $t/wchan 2>/dev/null)
  echo "$s" | $B awk -v w="${w:-0}" -v t="${t#/proc/}" "{ c=\$0; sub(/^[^(]*\\(/, \"\", c); sub(/\\).*/, \"\", c)
    n=split(\$0, f, \") \"); split(f[n], g, \" \"); printf \"%-12s %s %7d %-28s %s\\n\", t, g[1], (g[12]+g[13])/100, w, c }"
done | $B sort -k2,2 -k3,3nr' | run | { echo "pid/task     S  cpu(s) waits-in                     name"; cat; } ;;
  cpu) S=${2:-5}; printf '%s\n' 'B=/sbin/busybox
snap(){ for t in /proc/[0-9]*/task/[0-9]*; do s=$($B cat $t/stat 2>/dev/null) && echo "${t#/proc/} $s"; done; }
snap > /tmp/kd.a; $B sleep '"$S"'; snap > /tmp/kd.b
$B awk -v S='"$S"' "FNR==NR { c=\$0; sub(/.*\\) /, \"\", c); split(c, g, \" \"); a[\$1]=g[12]+g[13]; next }
  { c=\$0; sub(/.*\\) /, \"\", c); split(c, g, \" \"); n=\$0; sub(/^[^(]*\\(/, \"\", n); sub(/\\).*/, \"\", n)
    d=g[12]+g[13]-a[\$1]; if (d > 0) printf \"%6.1f%%  %-12s %s\\n\", d/S, \$1, n }" /tmp/kd.a /tmp/kd.b | $B sort -rn | $B head -n 25
$B rm -f /tmp/kd.a /tmp/kd.b' | run | { echo "  CPU%  pid/task     name   (100% = one core)"; cat; } ;;
  irq) S=${2:-5}; printf '%s\n' 'B=/sbin/busybox; $B cat /proc/interrupts > /tmp/kd.i; $B sleep '"$S"'
$B cat /proc/interrupts | $B awk -v S='"$S"' "FNR==NR { if (NR>1) { t=0; for(i=2;i<=5;i++) t+=\$i; a[\$1]=t }; next }
  FNR>1 { t=0; for(i=2;i<=5;i++) t+=\$i; d=t-a[\$1]; if (d > 0) { n=\"\"; for(i=6;i<=NF;i++) n=n\" \"\$i; printf \"%8.0f/s  %-5s%s\\n\", d/S, \$1, n } }" /tmp/kd.i - | $B sort -rn
$B rm -f /tmp/kd.i' | run ;;
  modules) printf 'cat /proc/modules\n' | run ;;
  *) sed -n '2,13p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
