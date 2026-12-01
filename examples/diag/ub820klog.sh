#!/bin/bash
# ub820klog.sh: stream the UB820's kernel log live to the PC, every line as it happens (2026-11-30).
# The player's kernel log buffer is only 16 KB (CONFIG_LOG_BUF_SHIFT=14, about 420 lines) and keeps no crash log, so
# the lines before a freeze are gone by the time we can look. One ssh holds /dev/kmsg open and every record lands
# here at once, with the PC time and the player's uptime. Read-only on the player.
#   - Reconnects every 10 s; records already saved are skipped (sequence numbers), a player reboot is marked.
#   - ssh keepalive 5 s x 3: a frozen player shows up as "LOST" within ~15 s, which timestamps the freeze.
# Log: ~/ub820-media/watch/kmsg-YYYYMMDD.log   Stop: pkill -f ub820klog.sh   Look: kdiag.sh log|follow
# Set UB820_HOST=<player-ip> and (optionally) UB820_KEY=<path to your ssh key>.
K="${UB820_KEY:+-i $UB820_KEY}"; D="root@${UB820_HOST:?set UB820_HOST=<player-ip>}"; L=$HOME/ub820-media/watch; S=$L/.kmsg.last
mkdir -p "$L"
note(){ echo "$(date +%T) == $*" >> "$L/kmsg-$(date +%Y%m%d).log"; }
while :; do
  note "connect"
  ssh $K -o ConnectTimeout=10 -o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o BatchMode=yes $D \
      /bin/busybox cat /dev/kmsg 2>/dev/null |
    gawk -v sf="$S" -v dir="$L" '
      BEGIN { last = -1; lts = -1; if ((getline l < sf) > 0) { split(l, a, " "); last = a[1] + 0; lts = a[2] + 0 } close(sf) }
      /^ / { next }                                        # continuation dictionary lines (" SUBSYSTEM=...")
      { semi = index($0, ";"); if (!semi) next
        split(substr($0, 1, semi - 1), h, ","); pr = h[1] % 8; seq = h[2] + 0; ts = h[3] + 0; msg = substr($0, semi + 1)
        f = dir "/kmsg-" strftime("%Y%m%d") ".log"
        if (seq <= last) { if (ts < lts) { print strftime("%T") " == player rebooted (log restarts)" >> f; last = -1 } else next }
        if (last >= 0 && seq > last + 1) print strftime("%T") " == " (seq - last - 1) " records lost (buffer overrun)" >> f
        printf "%s [%11.6f] <%d> %s\n", strftime("%T"), ts / 1e6, pr, msg >> f; fflush(f)
        last = seq; lts = ts; print seq, ts > sf; close(sf) }'
  note "LOST (player unreachable, frozen or rebooting)"
  sleep 10
done
