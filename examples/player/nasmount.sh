#!/bin/busybox sh
# nasmount.sh — NAS shares for the UB820 media player, always READ-ONLY. Per server: NFS v3 (kernel client, the
# default since 2026-11-30) or SMB2/3 (smbfs, our FUSE libsmb2 client). An NFS share whose mount fails is mounted
# over SMB instead when the server has an SMB login stored ("SMB fallback"; status says so).
# Settings: /conf/ub820media.conf (root-only 0600). Multi-server format (2026-11-29, "NAS_FORMAT=2"):
#   server 1 = NAS_NAME NAS_HOST NAS_USER NAS_PASS NAS_SHARES NAS_PROTO NAS_NFSROOT (the original keys + new ones)
#   server N = NASN_NAME NASN_HOST ... NASN_NFSROOT  (N = 2..9; numbers are stable: removing a server never
#              renumbers the others, so a kept password can never move to another host)
#   *_SHARES="Movies TV Music": the shares to mount (space separated, [A-Za-z0-9_.-]). *_PASS='...' (no ' inside).
#   *_PROTO=nfs|smb (absent = nfs). *_NFSROOT=/mnt/user (absent = /mnt/user, Unraid): NFS share S = NFSROOT/S.
#   *_USER/*_PASS: the SMB login; needed for SMB, optional (fallback only) for NFS.
# Mount points: /tmp/nas/<share> whatever the protocol. A share whose name an earlier server already uses goes to
# /tmp/nas/<name>/<share>.
# Commands:
#   start [N]        mount the selected shares that are not mounted yet (all servers, or server N). Never unmounts
#                    a live mount (only dead ones: ENOTCONN / ENOENT / ESTALE on the mount point).
#   sync             unmount what no longer matches the settings (share deselected, server moved, protocol switched,
#                    or an SMB fallback whose NFS export now answers), then start. Refused while something plays:
#                    it then waits in the background and runs once playback has stopped.
#   stop [N]         unmount every NAS share (or server N's);   restart [N] = stop + start
#                    ANY unmount is refused while a film or music plays (ub820play, ub820run.sh, the music session).
#   status           N<TAB>share<TAB>mountpoint<TAB>mounted|not<TAB>mounted-with(nfs|smb|-)<TAB>set-to(nfs|smb)<TAB>note
#   plan             N<TAB>share<TAB>mountpoint<TAB>host<TAB>proto<TAB>nfsroot<TAB>has-smb-user(0|1)
#   servers          N<TAB>name<TAB>host<TAB>user<TAB>haspass(0|1)<TAB>shares<TAB>proto<TAB>nfsroot  (never the password)
#   shares N [nfs|smb]  what server N offers: NFS export paths (nfsls) or SMB disk shares (smbfs --list-shares);
#                    "ERR <reason>" on failure. Default = the server's protocol.
#   setconf          edit the conf from key=value lines on stdin. op=save (n=1..9|new, name, host, proto, nfsroot,
#                    user, pass (blank = keep, only if host and user are unchanged), shares) | op=del | op=shares
#                    (shares=..., or paths=<NFS export paths>: sets NFSROOT + shares) | op=proto (proto=nfs|smb)
#                    | op=forget (drop the SMB login of an NFS server). Prints "OK <n> [remount]" / "ERR ...".
#   migrate [NAME]   single-server conf -> format 2, and an explicit *_PROTO line (nfs) for every server without one.
#                    Password lines are copied verbatim, never parsed into anything that is written.
# Log: /tmp/nasmount.log (never the password). After shares are mounted, media.cgi's search index is refreshed.
BB=/bin/busybox; CONF=${UB820_CONF:-/conf/ub820media.conf}; BIN=${UB820_BIN:-/tmp}; ROOT=/tmp/nas; LOG=/tmp/nasmount.log
MCGI=${UB820_MCGI:-/tmp/mediaweb/cgi-bin/media}; LCK=/tmp/nasmount.lck; T='	'; STD=/tmp/nasmount.st; WAITF=/tmp/nasmount.wait
NFSOPT=ro,vers=3,nolock,proto=tcp,soft,timeo=600,rsize=131072; KMOD=/lib/modules/4.4.8/kernel
log(){ echo "$($BB date '+%H:%M:%S') $*" >> $LOG; }
nopt(){ [ "$1" = 1 ] || echo "-n $1"; }               # server 1 needs no -n (works with the old smbfs too)
# something is playing (a film, or music through the same player): no unmount, no remount
playing(){ $BB pidof ub820play >/dev/null && return 0; $BB pgrep -f ub820run.sh >/dev/null 2>&1 && return 0
  p=$($BB cat ${UBM_DIR:-/tmp/ubm}/run.pid 2>/dev/null); [ -n "$p" ] && kill -0 "$p" 2>/dev/null; }
# anything mounted at that mount point (any filesystem: never stack a mount on a live one)
mounted(){ $BB awk -v m="$1" '$2 == m { f = 1 } END { exit !f }' /proc/mounts; }
mproto(){ $BB awk -v m="$1" '$2 == m { p = ($3 == "fuse") ? "smb" : ($3 ~ /^nfs/) ? "nfs" : $3 } END { print p }' /proc/mounts; }
npath(){ [ "$1" = / ] && echo "/$2" || echo "$1/$2"; }
# exclusive lock for anything that mounts, unmounts or writes the conf. A directory, not flock: an inherited lock fd
# would stay held by every smbfs daemon started under it. Stale locks (dead pid) are broken.
lock(){ i=0; while ! $BB mkdir $LCK 2>/dev/null; do
    p=$($BB cat $LCK/pid 2>/dev/null); if [ -n "$p" ] && ! kill -0 "$p" 2>/dev/null; then $BB rm -rf $LCK; continue; fi
    i=$((i+1)); [ $i -gt 240 ] && { echo "busy: another nasmount is running"; exit 4; }; $BB sleep 0.5; done
  echo $$ > $LCK/pid; trap '$BB rm -rf $LCK' EXIT; }
# --- the conf parser, shared by servers/plan/setconf: fills H U NM S P (haspass) PR XR per server 1..9; never keeps a password
CONFAWK='
function unq(v) { sub(/[ \r]+$/, "", v); if (length(v) >= 2 && (substr(v, 1, 1) == "\"" || substr(v, 1, 1) == q) && substr(v, length(v), 1) == substr(v, 1, 1)) v = substr(v, 2, length(v) - 2); return v }
function cparse(line,   e, k, v, n, f) {
  if (line !~ /^NAS[2-9]?_(NAME|HOST|USER|PASS|SHARES|PROTO|NFSROOT)=/) return 0
  e = index(line, "="); k = substr(line, 1, e - 1); v = unq(substr(line, e + 1))
  n = substr(k, 4, 1); if (n == "_") { n = 1; f = substr(k, 5) } else f = substr(k, 6)
  CN = n; CF = f
  if (f == "PASS") P[n] = (v != ""); else if (f == "HOST") H[n] = v; else if (f == "USER") U[n] = v
  else if (f == "NAME") NM[n] = v; else if (f == "PROTO") PR[n] = v; else if (f == "NFSROOT") XR[n] = v
  else { gsub(/[ \t]+/, " ", v); sub(/^ /, "", v); sub(/ $/, "", v); S[n] = v }
  return 1 }
function sname(n) { return NM[n] != "" ? NM[n] : "nas" n }
function proto(n) { return PR[n] == "smb" ? "smb" : "nfs" }
function nroot(n) { return XR[n] != "" ? XR[n] : "/mnt/user" }'
servers(){ [ -r "$CONF" ] || return 0
  $BB awk -v q="'" "$CONFAWK"'
  { cparse($0) }
  END { for (n = 1; n <= 9; n++) if (H[n] != "") printf "%d\t%s\t%s\t%s\t%d\t%s\t%s\t%s\n", n, sname(n), H[n], U[n], P[n], S[n], proto(n), nroot(n) }' "$CONF"; }
plan(){ [ -r "$CONF" ] || return 0
  $BB awk -v q="'" -v root="$ROOT" "$CONFAWK"'
  { cparse($0) }
  END { for (n = 1; n <= 9; n++) if (H[n] != "") { c = split(S[n], a, " ")
          for (i = 1; i <= c; i++) if (a[i] ~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ && !(a[i] in top)) top[a[i]] = n }
        for (n = 1; n <= 9; n++) if (H[n] != "") { c = split(S[n], a, " "); delete seen
          d = sname(n); if (d in top) d = "nas" n
          for (i = 1; i <= c; i++) { s = a[i]; if (s !~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ || (s in seen)) continue; seen[s] = 1
            printf "%d\t%s\t%s\t%s\t%s\t%s\t%d\n", n, s, (top[s] == n ? root "/" s : root "/" d "/" s), H[n], proto(n), nroot(n), (U[n] != "") } } }' "$CONF"; }
# current NAS mounts: mountpoint<TAB>host<TAB>share<TAB>nfs|smb<TAB>source ("smbfs#host/share" or "host:/export/path")
mounts(){ $BB awk -v r="$ROOT/" 'index($2, r) == 1 && ($3 == "fuse" || $3 ~ /^nfs/) { s = $1
    if ($3 == "fuse") { p = "smb"; x = s; sub(/^smbfs#/, "", x); h = x; sub(/\/.*/, "", h); sh = x; sub(/^[^\/]*\//, "", sh) }
    else { p = "nfs"; h = s; sub(/:.*/, "", h); sh = s; sub(/.*\//, "", sh) }
    print $2 "\t" h "\t" sh "\t" p "\t" s }' /proc/mounts; }
kick_index(){ [ -f "$MCGI" ] || return 0
  $BB setsid $BB nice -n 19 $BB sh "$MCGI" --index "$@" < /dev/null > /dev/null 2>&1 & }
# the NFS client modules ship with the firmware but are not loaded at boot (order matters; a 2nd insmod only errors)
nfs_mods(){ $BB grep -q '^nfsv3 ' /proc/modules && return 0
  for m in fs/nfs_common/grace net/sunrpc/sunrpc fs/lockd/lockd fs/nfs/nfs fs/nfs/nfsv3; do
    $BB grep -q "^${m##*/} " /proc/modules || $BB insmod $KMOD/$m.ko 2>> $LOG || log "insmod ${m##*/} failed"; done
  $BB grep -q '^nfsv3 ' /proc/modules && log "NFS modules loaded"; }
# nfs_mount HOST EXPORTPATH MOUNTPOINT: prints the reason on failure. SIGKILL: a mount stuck in an RPC wait ignores TERM.
nfs_mount(){ nfs_mods || { echo "the NFS client modules did not load"; return 1; }
  e=$($BB timeout -s KILL 45 $BB mount -t nfs -o $NFSOPT "$1:$2" "$3" 2>&1 < /dev/null); rc=$?
  [ $rc = 0 ] && return 0
  mounted "$3" && { $BB umount -l "$3" 2>/dev/null; }     # never leave a half-made mount behind
  [ $rc = 137 ] && { echo "no answer from the NFS server within 45 s"; return 1; }
  e=$(printf '%s\n' "$e" | $BB tail -n 1 | $BB tr -d '\r'); e=${e##*: }
  case "$e" in "Permission denied") e="not exported to this player";; esac   # what mountd answers for a missing export too
  echo "${e:-mount failed (rc $rc)} ($2)"; return 1; }
smb_mount(){ lf=/tmp/smbfs-$2.log; [ "$1" = 1 ] || lf=/tmp/smbfs-$1.$2.log
  [ -x $BIN/smbfs ] || { echo "no $BIN/smbfs"; return 1; }
  $BB timeout 40 $BIN/smbfs -c "$CONF" $(nopt $1) "$2" "$3" 2>> $lf < /dev/null && return 0
  echo "SMB mount failed (see $lf)"; return 1; }
note(){ $BB mkdir -p $STD; if [ -n "$3" ]; then printf '%s\n' "$3" | $BB head -c 200 > "$STD/$1.$2"; else $BB rm -f "$STD/$1.$2"; fi; }
start(){ want=$1
  [ -r "$CONF" ] || { echo "no $CONF"; return 1; }
  rc=0; new=""; plan > /tmp/nasmount.plan.$$
  while IFS="$T" read -r n s mp h pr root hu; do
    [ -z "$want" ] || [ "$n" = "$want" ] || continue
    if mounted "$mp"; then
      # a mount whose smbfs died answers ENOTCONN at once; a share the server stopped exporting ENOENT / ESTALE:
      # drop it and mount again. A slow answer (timeout) counts as alive, so a share that is streaming is never touched.
      e=$($BB timeout 20 $BB stat "$mp" 2>&1 >/dev/null)
      case "$e" in *"not connected"*|*"No such file"*|*"Stale"*) echo "$s: dead mount, remounting"; log "dead mount $mp"; $BB umount -l "$mp" 2>/dev/null;;
        *) ap=$(mproto "$mp"); echo "$s: already mounted ($ap)"; continue;; esac; fi
    $BB mkdir -p "$mp" 2>/dev/null
    if [ "$pr" = nfs ]; then
      if e=$(nfs_mount "$h" "$(npath "$root" "$s")" "$mp"); then
        echo "$s: mounted (NFS)"; log "mounted $n:$s on $mp (nfs)"; note $n "$s" ""; new="$new $mp"; continue; fi
      log "nfs mount $n:$s failed: $e"
      if [ "$hu" = 1 ] && e2=$(smb_mount $n "$s" "$mp"); then
        echo "$s: mounted over SMB (fallback; NFS failed: $e)"; log "mounted $n:$s on $mp (smb fallback)"
        note $n "$s" "NFS failed: $e"; new="$new $mp"; continue; fi
      [ "$hu" = 1 ] && e="NFS: $e; SMB fallback: $e2"
      echo "$s: FAILED ($e)"; note $n "$s" "$e"; rc=1
    else
      if e=$(smb_mount $n "$s" "$mp"); then echo "$s: mounted (SMB)"; log "mounted $n:$s on $mp (smb)"; note $n "$s" ""; new="$new $mp"
      else echo "$s: FAILED ($e)"; log "mount $n:$s failed"; note $n "$s" "$e"; rc=1; fi
    fi
  done < /tmp/nasmount.plan.$$
  $BB rm -f /tmp/nasmount.plan.$$
  [ -n "$new" ] && kick_index $new
  return $rc; }
umount1(){ $BB timeout -s KILL 15 $BB umount "$1" 2>/dev/null || $BB umount -l "$1" 2>/dev/null; echo "unmounted $1"; log "unmounted $1"
  $BB rmdir "$1" 2>/dev/null; [ "${1%/*}" = "$ROOT" ] || $BB rmdir "${1%/*}" 2>/dev/null; }   # empty mount points only
# stop [N]: server N's mounts = those its plan places, plus any other mount of its host that it no longer selects
stop(){ want=$1
  if playing; then echo "refused: a film or music is playing, stop it first"; log "unmount refused (playing)"; return 3; fi
  plan > /tmp/nasmount.plan.$$; mounts > /tmp/nasmount.m.$$
  $BB awk -F "$T" -v w="$want" 'FILENAME == ARGV[1] { pn[$3] = $1; if (!($4 in hn)) hn[$4] = $1; next }
    { n = ($1 in pn) ? pn[$1] : (($2 in hn) ? hn[$2] : 0); if (w == "" || n == w) print $1 }' \
    /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ > /tmp/nasmount.u.$$
  while IFS= read -r m; do umount1 "$m"; done < /tmp/nasmount.u.$$
  $BB rm -f /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ /tmp/nasmount.u.$$
  return 0; }
# sync-later: started by a refused sync; waits (max 12 h) until nothing plays, then syncs once
later(){ p=$($BB cat $WAITF 2>/dev/null); [ -n "$p" ] && kill -0 "$p" 2>/dev/null && return 0
  $BB setsid $BB sh "$0" sync-later < /dev/null >> /tmp/nasmount.out 2>&1 & }
# sync: what is mounted is compared with the plan, per mount point:
#   gone (no longer selected) / moved (other host or export path) / proto (set to SMB, mounted over NFS) -> unmount;
#   set to NFS but mounted over SMB (a fallback, or switched back to NFS) -> unmount only once the NFS export
#   answers (a test mount outside /tmp/nas), so a working SMB fallback is never dropped for a dead NFS server.
sync(){ plan > /tmp/nasmount.plan.$$; mounts > /tmp/nasmount.m.$$
  $BB awk -F "$T" 'function np(r, s) { return (r == "/" ? "" : r) "/" s }
    FILENAME == ARGV[1] { W[$3] = 1; WH[$3] = $4; WS[$3] = $2; WP[$3] = $5; WR[$3] = $6; WN[$3] = $1; next }
    { m = $1; if (!(m in W)) { print m "\tgone"; next }
      if ($4 == "nfs") { if (WP[m] != "nfs") print m "\tproto"; else if ($5 != WH[m] ":" np(WR[m], WS[m])) print m "\tmoved" }
      else if ($5 != "smbfs#" WH[m] "/" WS[m]) print m "\tmoved"
      else if (WP[m] == "nfs") print m "\tupgrade\t" WH[m] "\t" np(WR[m], WS[m]) "\t" WN[m] "\t" WS[m] }' \
    /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$ > /tmp/nasmount.u.$$
  $BB rm -f /tmp/nasmount.plan.$$ /tmp/nasmount.m.$$
  if [ -s /tmp/nasmount.u.$$ ]; then
    if playing; then echo "waiting: a film or music is playing; $($BB wc -l < /tmp/nasmount.u.$$) share(s) change over once it stops"
      log "sync unmount deferred (playing)"; later
    else while IFS="$T" read -r m why h p n s; do
        if [ "$why" = upgrade ]; then
          pd=/tmp/nasprobe.$$; $BB mkdir -p $pd
          if e=$(nfs_mount "$h" "$p" $pd); then $BB umount $pd 2>/dev/null || $BB umount -l $pd; $BB rmdir $pd
            echo "$s: NFS export answers, switching from SMB to NFS"; log "nfs back for $m"; umount1 "$m"
          else $BB rmdir $pd 2>/dev/null; echo "$s: stays on SMB (NFS: $e)"; note $n "$s" "NFS failed: $e"; fi
        else umount1 "$m"; fi
      done < /tmp/nasmount.u.$$; fi; fi
  $BB rm -f /tmp/nasmount.u.$$
  start; }
status(){ plan | while IFS="$T" read -r n s mp h pr root hu; do
    if mounted "$mp"; then st=mounted; ap=$(mproto "$mp"); else st=not; ap=-; fi
    nt=""; [ "$ap" = "$pr" ] || nt=$($BB head -n 1 "$STD/$n.$s" 2>/dev/null | $BB tr -d '\t')
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$n" "$s" "$mp" "$st" "$ap" "$pr" "$nt"; done; }
shares(){ case "$1" in [1-9]) ;; *) echo "ERR bad server number"; return 2;; esac
  L=$(servers | $BB awk -F "$T" -v n="$1" '$1 == n'); [ -n "$L" ] || { echo "ERR no server $1"; return 2; }
  pr=${2:-$(printf '%s' "$L" | $BB cut -f7)}; h=$(printf '%s' "$L" | $BB cut -f3)
  if [ "$pr" = nfs ]; then
    [ -x $BIN/nfsls ] || { echo "ERR no $BIN/nfsls"; return 1; }
    out=$($BB timeout -s KILL 30 $BIN/nfsls "$h" 2> /tmp/nasmount.ls.$$ < /dev/null); rc=$?
    if [ $rc = 0 ]; then printf '%s\n' "$out" | $BB cut -f1 | $BB grep '^/' | $BB sort
    else e=$($BB tail -n 1 /tmp/nasmount.ls.$$ | $BB sed 's/^nfsls: //'); [ $rc = 137 ] && e="no answer within 30 s"
      echo "ERR ${e:-failed (rc $rc)}"; fi
  else
    [ -x $BIN/smbfs ] || { echo "ERR no $BIN/smbfs"; return 1; }
    out=$($BB timeout 30 $BIN/smbfs -c "$CONF" $(nopt $1) --list-shares 2> /tmp/nasmount.ls.$$ < /dev/null); rc=$?
    if [ $rc = 0 ]; then printf '%s\n' "$out" | $BB grep -v '^$'
    else e=$($BB grep -v '^smbfs: start' /tmp/nasmount.ls.$$ | $BB tail -n 1 | $BB cut -d' ' -f2- | $BB tr -d '\r')
      [ $rc = 143 ] && e="no answer within 30 s"; echo "ERR ${e:-failed (rc $rc)}"; fi
  fi
  $BB rm -f /tmp/nasmount.ls.$$; return $rc; }
# setconf: the request comes on stdin (the password only ever travels through pipes, never argv, env or a file other
# than the conf). The lines an op replaces are dropped and written again at the end; every other line is copied
# verbatim (a kept password line too). Written to CONF.new (0600), then renamed.
setconf(){ ( umask 077; [ -f "$CONF" ] || : > "$CONF"
  $BB awk -v q="'" -v out="$CONF.new" "$CONFAWK"'
  function die(m) { print "ERR " m; bad = 1; exit 1 }
  function okroot(r) { return r ~ /^\/[A-Za-z0-9_.\/-]*$/ && r !~ /(^|\/)\.\.?(\/|$)/ && r !~ /\/\// && length(r) <= 128 }
  FNR == NR { e = index($0, "="); if (e) R[substr($0, 1, e - 1)] = substr($0, e + 1); next }
  { L[++nl] = $0; if (cparse($0)) { own[nl] = CN; fld[nl] = CF } }
  END { if (bad) exit 1
    op = R["op"]; n = R["n"]; isnew = 0
    if (op != "save" && op != "del" && op != "shares" && op != "proto" && op != "forget") die("bad request")   # never fall through to "drop server n"
    if (op == "save" && n == "new") { isnew = 1; for (n = 1; n <= 9 && H[n] != ""; n++); if (n > 9) die("all 9 server slots are used") }
    if (n !~ /^[1-9]$/) die("bad server number")
    if (op != "save" && H[n] == "") die("no server " n)
    pf = (n == 1) ? "NAS_" : "NAS" n "_"; sh = R["shares"]; setroot = 0
    if (op == "shares" && ("paths" in R)) {   # NFS exports picked from the list: one parent folder, names = basenames
      pp = R["paths"]; gsub(/[ \t]+/, " ", pp); sub(/^ /, "", pp); sub(/ $/, "", pp); c = split(pp, a, " "); sh = ""; nr = ""
      for (i = 1; i <= c; i++) { p = a[i]; sub(/\/+$/, "", p); if (!okroot(p)) die("export path not supported: " a[i])
        b = p; sub(/.*\//, "", b); d = substr(p, 1, length(p) - length(b) - 1); if (d == "") d = "/"
        if (nr != "" && d != nr) die("pick exports from one folder (" nr " and " d ")"); nr = d; sh = sh " " b }
      if (c) setroot = 1 }
    gsub(/[ \t]+/, " ", sh); sub(/^ /, "", sh); sub(/ $/, "", sh)
    if (op == "save" || op == "shares") { c = split(sh, a, " "); if (c > 16) die("too many shares")
      for (i = 1; i <= c; i++) if (a[i] !~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/ || length(a[i]) > 40) die("share names: letters, digits, _ . - only") }
    keep = 0; rem = 0
    if (op == "proto") { pr = R["proto"]; if (pr != "nfs" && pr != "smb") die("protocol: nfs or smb")
      if (pr == "smb" && U[n] == "") die("SMB needs a user name and password") }
    if (op == "forget" && proto(n) == "smb") die("this server uses SMB: switch it to NFS first")
    if (op == "save") { name = R["name"]; host = R["host"]; user = R["user"]; pass = R["pass"]
      pr = R["proto"]; if (pr == "") pr = isnew ? "nfs" : proto(n); if (pr != "nfs" && pr != "smb") die("protocol: nfs or smb")
      nr = ("nfsroot" in R) ? R["nfsroot"] : XR[n]; sub(/\/+$/, "", nr); if (nr == "" && ("nfsroot" in R) && R["nfsroot"] ~ /^\/+$/) nr = "/"
      if (nr == "") nr = "/mnt/user"; if (!okroot(nr)) die("NFS folder: a path like /mnt/user")
      setroot = 1
      if (name == "") name = "nas" n
      if (name !~ /^[A-Za-z0-9][A-Za-z0-9_-]*$/ || length(name) > 24) die("name: letters, digits, _ - (max 24)")
      if (host !~ /^[A-Za-z0-9][A-Za-z0-9.-]*$/ || length(host) > 64) die("server: a host name or IP address")
      if (pr == "smb" && user == "") die("SMB needs a user name")
      if (user != "" && (user !~ /^[A-Za-z0-9._@-]+$/ || length(user) > 64)) die("user: letters, digits, . _ @ -")
      if (index(pass, q) || pass ~ /[[:cntrl:]]/ || length(pass) > 128) die("the password cannot contain a single quote")
      if (user == "" && pass != "") die("a password needs a user name")
      for (m = 1; m <= 9; m++) if (m != n && H[m] != "" && sname(m) == name) die("another server is already called " name)
      if (pass == "" && !isnew && user != "") { if (H[n] == host && U[n] == user) keep = 1
        else if (P[n]) die("the server or user changed: type the SMB password again" (pr == "nfs" ? " (or clear the SMB user)" : "")) }
      rem = !isnew && pr == "smb" && proto(n) == "smb" && H[n] == host && (U[n] != user || pass != "") }
    fmt = 0; for (i = 1; i <= nl; i++) if (L[i] ~ /^NAS_FORMAT=/) fmt = 1
    if (!fmt) print "NAS_FORMAT=2" > out
    for (i = 1; i <= nl; i++) {
      f = fld[i]
      if (own[i] == n && (op == "save" || op == "del" || (op == "shares" && (f == "SHARES" || (setroot && f == "NFSROOT"))) ||
                          (op == "proto" && f == "PROTO") || (op == "forget" && (f == "USER" || f == "PASS")))) {
        if (keep && f == "PASS") kp = L[i]; continue }
      print L[i] > out }
    if (op == "save") { print pf "NAME=" name > out; print pf "HOST=" host > out
      if (user != "") print pf "USER=" user > out
      if (keep && kp != "") print kp > out; else if (pass != "") print pf "PASS=" q pass q > out }
    if (op == "save" || op == "proto") print pf "PROTO=" pr > out
    if (setroot && nr != "/mnt/user") print pf "NFSROOT=" nr > out
    if (op == "save" || op == "shares") print pf "SHARES=\"" sh "\"" > out
    close(out); r = rem ? " remount" : ""; print "OK " n r }' - "$CONF" ) || { $BB rm -f "$CONF.new"; return 1; }
  $BB chmod 600 "$CONF.new" && $BB mv -f "$CONF.new" "$CONF"; log "conf updated"; }
migrate(){ [ -f "$CONF" ] || { echo "no $CONF"; return 1; }
  if $BB grep -q '^NAS_FORMAT=' "$CONF"; then echo "already format 2"
  else nm=${1:-nas1}; case "$nm" in ""|*[!A-Za-z0-9_-]*) echo "bad name"; return 2;; esac
    ( umask 077; $BB cp "$CONF" "$CONF.new" &&
      { echo "# 2026-11-29 multi-server format: server 1 = NAS_*, servers 2..9 = NAS2_* .. NAS9_* (see nasmount.sh)."
        $BB grep -q '^NAS_NAME=' "$CONF" || echo "NAS_NAME=$nm"; echo "NAS_FORMAT=2"; } >> "$CONF.new" ) &&
      $BB chmod 600 "$CONF.new" && $BB mv -f "$CONF.new" "$CONF" && { echo "migrated"; log "conf migrated to format 2"; } || return 1; fi
  # 2026-11-30: NFS is the default; write it down for every server that has no protocol line yet
  for n in $($BB awk -v q="'" "$CONFAWK"' { cparse($0) } END { for (n = 1; n <= 9; n++) if (H[n] != "" && PR[n] == "") print n }' "$CONF"); do
    r=$(printf 'op=proto\nn=%s\nproto=nfs\n' "$n" | setconf); echo "server $n: protocol NFS ($r)"; done; }
case "$1" in
  start) lock; start "$2";;
  stop) lock; stop "$2";;
  restart) lock; stop "$2"; start "$2";;   # a refused unmount (film playing) still mounts what is missing
  sync) lock; sync;;
  sync-later) echo $$ > $WAITF; i=0; while playing && [ $i -lt 2880 ]; do $BB sleep 15; i=$((i+1)); done
    $BB rm -f $WAITF; lock; echo "playback stopped: applying the NAS changes"; sync;;
  status) status;;
  plan) plan;;
  servers) servers;;
  shares) shares "$2" "$3";;
  setconf) lock; setconf;;
  migrate) lock; migrate "$2";;
  *) echo "usage: $0 {start|stop|restart [N]|sync|status|plan|servers|shares N [nfs|smb]|setconf|migrate [NAME]}"; exit 2;;
esac
