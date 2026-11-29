#!/bin/busybox sh
# nasmount.sh — NAS shares for the UB820 media player: SMB2/3 through smbfs (FUSE, our libsmb2 client), always READ-ONLY.
# Settings: /conf/ub820media.conf (root-only 0600). Multi-server format (2026-11-29, "NAS_FORMAT=2"):
#   server 1 = NAS_NAME NAS_HOST NAS_USER NAS_PASS NAS_SHARES      (the original single-server keys, unchanged)
#   server N = NASN_NAME NASN_HOST NASN_USER NASN_PASS NASN_SHARES  (N = 2..9; numbers are stable: removing a
#              server never renumbers the others, so a kept password can never move to another host)
#   *_SHARES="Movies TV Music": the shares to mount (space separated, [A-Za-z0-9_.-]). *_PASS='...' (no ' inside).
# Mount points: /tmp/nas/<share>. A share whose name an earlier server already uses goes to /tmp/nas/<name>/<share>.
# Commands:
#   start [N]        mount the selected shares that are not mounted yet (all servers, or server N). Never unmounts.
#   sync             unmount shares that are no longer selected (or whose server moved), then start
#   stop [N]         unmount every NAS share (or server N's);   restart [N] = stop + start
#                    ANY unmount is refused while a film plays (pidof ub820play): it may be playing from that share.
#   status           N<TAB>share<TAB>mountpoint<TAB>mounted|not          (the selected shares)
#   plan             N<TAB>share<TAB>mountpoint<TAB>host
#   servers          N<TAB>name<TAB>host<TAB>user<TAB>haspass(0|1)<TAB>shares   (never the password itself)
#   shares N         the disk shares server N offers its account (smbfs --list-shares); "ERR <reason>" on failure
#   setconf          edit the conf from key=value lines on stdin: op=save|del|shares, n=1..9|new, name, host, user,
#                    pass (blank = keep, only if host and user are unchanged), shares. Prints "OK <n> [remount]" / "ERR ..."
#   migrate [NAME]   single-server conf -> format 2: appends NAS_NAME + NAS_FORMAT; the password line is not touched
# Log: /tmp/nasmount.log (never the password). After shares are mounted, media.cgi's search index is refreshed.
BB=/bin/busybox; CONF=${UB820_CONF:-/conf/ub820media.conf}; BIN=${UB820_BIN:-/tmp}; ROOT=/tmp/nas; LOG=/tmp/nasmount.log
MCGI=${UB820_MCGI:-/tmp/mediaweb/cgi-bin/media}; LCK=/tmp/nasmount.lck; T='	'
log(){ echo "$($BB date '+%H:%M:%S') $*" >> $LOG; }
nopt(){ [ "$1" = 1 ] || echo "-n $1"; }               # server 1 needs no -n (works with the old smbfs too)
playing(){ $BB pidof ub820play >/dev/null; }
mounted(){ $BB grep -qF " $1 fuse" /proc/mounts; }
# exclusive lock for anything that mounts, unmounts or writes the conf. A directory, not flock: an inherited lock fd
# would stay held by every smbfs daemon started under it. Stale locks (dead pid) are broken.
lock(){ i=0; while ! $BB mkdir $LCK 2>/dev/null; do
    p=$($BB cat $LCK/pid 2>/dev/null); if [ -n "$p" ] && ! kill -0 "$p" 2>/dev/null; then $BB rm -rf $LCK; continue; fi
    i=$((i+1)); [ $i -gt 240 ] && { echo "busy: another nasmount is running"; exit 4; }; $BB sleep 0.5; done
  echo $$ > $LCK/pid; trap '$BB rm -rf $LCK' EXIT; }
# --- the conf parser, shared by servers/plan/setconf: fills H U NM S P (haspass) per server 1..9; never keeps a password
CONFAWK='
function unq(v) { sub(/[ \r]+$/, "", v); if (length(v) >= 2 && (substr(v, 1, 1) == "\"" || substr(v, 1, 1) == q) && substr(v, length(v), 1) == substr(v, 1, 1)) v = substr(v, 2, length(v) - 2); return v }
function cparse(line,   e, k, v, n, f) {
  if (line !~ /^NAS[2-9]?_(NAME|HOST|USER|PASS|SHARES)=/) return 0
  e = index(line, "="); k = substr(line, 1, e - 1); v = unq(substr(line, e + 1))
  n = substr(k, 4, 1); if (n == "_") { n = 1; f = substr(k, 5) } else f = substr(k, 6)
  CN = n; CF = f
  if (f == "PASS") P[n] = (v != ""); else if (f == "HOST") H[n] = v; else if (f == "USER") U[n] = v
  else if (f == "NAME") NM[n] = v; else { gsub(/[ \t]+/, " ", v); sub(/^ /, "", v); sub(/ $/, "", v); S[n] = v }
  return 1 }
function sname(n) { return NM[n] != "" ? NM[n] : "nas" n }'
servers(){ [ -r "$CONF" ] || return 0
  $BB awk -v q="'" "$CONFAWK"'
  { cparse($0) }
  END { for (n = 1; n <= 9; n++) if (H[n] != "") printf "%d\t%s\t%s\t%s\t%d\t%s\n", n, sname(n), H[n], U[n], P[n], S[n] }' "$CONF"; }
plan(){ [ -r "$CONF" ] || return 0
  $BB awk -v q="'" -v root="$ROOT" "$CONFAWK"'
  { cparse($0) }
  END { for (n = 1; n <= 9; n++) if (H[n] != "") { c = split(S[n], a, " ")
          for (i = 1; i <= c; i++) if (a[i] ~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ && !(a[i] in top)) top[a[i]] = n }
        for (n = 1; n <= 9; n++) if (H[n] != "") { c = split(S[n], a, " "); delete seen
          d = sname(n); if (d in top) d = "nas" n
          for (i = 1; i <= c; i++) { s = a[i]; if (s !~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ || (s in seen)) continue; seen[s] = 1
            printf "%d\t%s\t%s\t%s\n", n, s, (top[s] == n ? root "/" s : root "/" d "/" s), H[n] } } }' "$CONF"; }
# current NAS mounts: mountpoint<TAB>host<TAB>share (from the smbfs source "smbfs#host/share")
mounts(){ $BB awk -v r="$ROOT/" '$3 == "fuse" && index($2, r) == 1 { s = $1; sub(/^smbfs#/, "", s); h = s; sub(/\/.*/, "", h); sub(/^[^\/]*\//, "", s); print $2 "\t" h "\t" s }' /proc/mounts; }
kick_index(){ [ -f "$MCGI" ] || return 0
  $BB setsid $BB nice -n 19 $BB sh "$MCGI" --index "$@" < /dev/null > /dev/null 2>&1 & }
start(){ want=$1
  [ -r "$CONF" ] || { echo "no $CONF"; return 1; }
  [ -x $BIN/smbfs ] || { echo "no $BIN/smbfs"; return 1; }
  rc=0; new=""; plan > /tmp/nasmount.plan.$$
  while IFS="$T" read -r n s mp h; do
    [ -z "$want" ] || [ "$n" = "$want" ] || continue
    if mounted "$mp"; then
      # a mount whose smbfs died answers ENOTCONN at once: drop it and mount again. A slow answer (timeout) counts as
      # alive, so a share that is streaming is never touched.
      e=$($BB timeout 20 $BB stat "$mp" 2>&1 >/dev/null)
      case "$e" in *"not connected"*) echo "$s: dead mount, remounting"; log "dead mount $mp"; $BB umount -l "$mp" 2>/dev/null;;
        *) echo "$s: already mounted"; continue;; esac; fi
    $BB mkdir -p "$mp" 2>/dev/null
    lf=/tmp/smbfs-$s.log; [ "$n" = 1 ] || lf=/tmp/smbfs-$n.$s.log
    if $BB timeout 40 $BIN/smbfs -c "$CONF" $(nopt $n) "$s" "$mp" 2>> $lf < /dev/null; then
      echo "$s: mounted"; log "mounted $n:$s on $mp"; new="$new $mp"
    else echo "$s: FAILED (see $lf)"; log "mount $n:$s failed"; rc=1; fi
  done < /tmp/nasmount.plan.$$
  $BB rm -f /tmp/nasmount.plan.$$
  [ -n "$new" ] && kick_index $new
  return $rc; }
umount1(){ $BB umount "$1" 2>/dev/null || $BB umount -l "$1" 2>/dev/null; echo "unmounted $1"; log "unmounted $1"
  $BB rmdir "$1" 2>/dev/null; [ "${1%/*}" = "$ROOT" ] || $BB rmdir "${1%/*}" 2>/dev/null; }   # empty mount points only
# stop [N]: server N's mounts = those its plan places, plus any other mount of its host that it no longer selects
stop(){ want=$1
  if playing; then echo "refused: a film is playing, stop it first"; log "unmount refused (playing)"; return 3; fi
  plan > /tmp/nasmount.plan.$$; mounts > /tmp/nasmount.m.$$
  $BB awk -F "$T" -v w="$want" 'FILENAME == ARGV[1] { pn[$3] = $1; if (!($4 in hn)) hn[$4] = $1; next }
    { n = ($1 in pn) ? pn[$1] : (($2 in hn) ? hn[$2] : 0); if (w == "" || n == w) print $1 }' \
    /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ > /tmp/nasmount.u.$$
  while IFS= read -r m; do umount1 "$m"; done < /tmp/nasmount.u.$$
  $BB rm -f /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ /tmp/nasmount.u.$$
  return 0; }
# sync: unmount what the plan no longer has at that mount point (deselected, removed, or moved host), then start
sync(){ plan > /tmp/nasmount.plan.$$; mounts > /tmp/nasmount.m.$$
  $BB awk -F "$T" 'FILENAME == ARGV[1] { want[$3] = $4 "\t" $2; next } !($1 in want) || want[$1] != $2 "\t" $3 { print $1 }' \
    /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ > /tmp/nasmount.u.$$
  $BB rm -f /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$
  if [ -s /tmp/nasmount.u.$$ ]; then
    if playing; then echo "refused: a film is playing; $($BB wc -l < /tmp/nasmount.u.$$) share(s) stay mounted until it stops"; log "sync unmount refused (playing)"
    else while IFS= read -r m; do umount1 "$m"; done < /tmp/nasmount.u.$$; fi; fi
  $BB rm -f /tmp/nasmount.u.$$
  start; }
status(){ plan | while IFS="$T" read -r n s mp h; do mounted "$mp" && st=mounted || st=not; printf '%s\t%s\t%s\t%s\n' "$n" "$s" "$mp" "$st"; done; }
shares(){ case "$1" in [1-9]) ;; *) echo "ERR bad server number"; return 2;; esac
  [ -x $BIN/smbfs ] || { echo "ERR no $BIN/smbfs"; return 1; }
  out=$($BB timeout 30 $BIN/smbfs -c "$CONF" $(nopt $1) --list-shares 2> /tmp/nasmount.ls.$$ < /dev/null); rc=$?
  if [ $rc = 0 ]; then printf '%s\n' "$out" | $BB grep -v '^$'
  else e=$($BB grep -v '^smbfs: start' /tmp/nasmount.ls.$$ | $BB tail -n 1 | $BB cut -d' ' -f2- | $BB tr -d '\r')
    [ $rc = 143 ] && e="no answer within 30 s"; echo "ERR ${e:-failed (rc $rc)}"; fi
  $BB rm -f /tmp/nasmount.ls.$$; return $rc; }
# setconf: the request comes on stdin (the password only ever travels through pipes, never argv, env or a file other
# than the conf). Lines of the server being edited are dropped and written again at the end; every other line is
# copied verbatim (a kept password line too). Written to CONF.new (0600), then renamed.
setconf(){ ( umask 077; [ -f "$CONF" ] || : > "$CONF"
  $BB awk -v q="'" -v out="$CONF.new" "$CONFAWK"'
  function die(m) { print "ERR " m; bad = 1; exit 1 }
  FNR == NR { e = index($0, "="); if (e) R[substr($0, 1, e - 1)] = substr($0, e + 1); next }
  { L[++nl] = $0; if (cparse($0)) { own[nl] = CN; fld[nl] = CF } }
  END { if (bad) exit 1
    op = R["op"]; n = R["n"]; isnew = 0
    if (op != "save" && op != "del" && op != "shares") die("bad request")   # never fall through to "drop server n"
    if (op == "save" && n == "new") { isnew = 1; for (n = 1; n <= 9 && H[n] != ""; n++); if (n > 9) die("all 9 server slots are used") }
    if (n !~ /^[1-9]$/) die("bad server number")
    if (op != "save" && H[n] == "") die("no server " n)
    pf = (n == 1) ? "NAS_" : "NAS" n "_"; sh = R["shares"]; gsub(/[ \t]+/, " ", sh); sub(/^ /, "", sh); sub(/ $/, "", sh)
    if (op == "save" || op == "shares") { c = split(sh, a, " "); if (c > 16) die("too many shares")
      for (i = 1; i <= c; i++) if (a[i] !~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ || length(a[i]) > 40) die("share names: letters, digits, _ . - only") }
    keep = 0; rem = 0
    if (op == "save") { name = R["name"]; host = R["host"]; user = R["user"]; pass = R["pass"]
      if (name == "") name = "nas" n
      if (name !~ /^[A-Za-z0-9][A-Za-z0-9_-]*$/ || length(name) > 24) die("name: letters, digits, _ - (max 24)")
      if (host !~ /^[A-Za-z0-9][A-Za-z0-9.-]*$/ || length(host) > 64) die("server: a host name or IP address")
      if (user !~ /^[A-Za-z0-9._@-]+$/ || length(user) > 64) die("user: letters, digits, . _ @ -")
      if (index(pass, q) || pass ~ /[[:cntrl:]]/ || length(pass) > 128) die("the password cannot contain a single quote")
      for (m = 1; m <= 9; m++) if (m != n && H[m] != "" && sname(m) == name) die("another server is already called " name)
      if (pass == "" && !isnew) { if (H[n] == host && U[n] == user) keep = 1; else if (P[n]) die("type the password again: the server or user changed") }
      rem = !isnew && (H[n] != host || U[n] != user || pass != "") }
    fmt = 0; for (i = 1; i <= nl; i++) if (L[i] ~ /^NAS_FORMAT=/) fmt = 1
    if (!fmt) print "NAS_FORMAT=2" > out
    for (i = 1; i <= nl; i++) {
      if (own[i] == n && (op != "shares" || fld[i] == "SHARES")) { if (keep && fld[i] == "PASS") kp = L[i]; continue }
      print L[i] > out }
    if (op == "save") { print pf "NAME=" name > out; print pf "HOST=" host > out; print pf "USER=" user > out
      if (keep && kp != "") print kp > out; else if (pass != "") print pf "PASS=" q pass q > out }
    if (op == "save" || op == "shares") print pf "SHARES=\"" sh "\"" > out
    close(out); r = rem ? " remount" : ""; print "OK " n r }' - "$CONF" ) || { $BB rm -f "$CONF.new"; return 1; }
  $BB chmod 600 "$CONF.new" && $BB mv -f "$CONF.new" "$CONF"; log "conf updated"; }
migrate(){ [ -f "$CONF" ] || { echo "no $CONF"; return 1; }
  $BB grep -q '^NAS_FORMAT=' "$CONF" && { echo "already format 2"; return 0; }
  nm=${1:-nas1}; case "$nm" in ""|*[!A-Za-z0-9_-]*) echo "bad name"; return 2;; esac
  ( umask 077; $BB cp "$CONF" "$CONF.new" &&
    { echo "# 2026-11-29 multi-server format: server 1 = NAS_*, servers 2..9 = NAS2_* .. NAS9_* (see nasmount.sh)."
      $BB grep -q '^NAS_NAME=' "$CONF" || echo "NAS_NAME=$nm"; echo "NAS_FORMAT=2"; } >> "$CONF.new" ) &&
    $BB chmod 600 "$CONF.new" && $BB mv -f "$CONF.new" "$CONF" && { echo "migrated"; log "conf migrated to format 2"; }; }
case "$1" in
  start) lock; start "$2";;
  stop) lock; stop "$2";;
  restart) lock; stop "$2"; start "$2";;   # a refused unmount (film playing) still mounts what is missing
  sync) lock; sync;;
  status) status;;
  plan) plan;;
  servers) servers;;
  shares) shares "$2";;
  setconf) lock; setconf;;
  migrate) lock; migrate "$2";;
  *) echo "usage: $0 {start|stop|restart [N]|sync|status|plan|servers|shares N|setconf|migrate [NAME]}"; exit 2;;
esac
