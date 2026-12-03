#!/bin/busybox sh
# media.cgi — LAN web remote for the UB820 native player (busybox httpd, port 8822).
#   /cgi-bin/media              library + now playing (live status via ?st=1)
#   ?info=N                     file N: streams + play buttons per audio track
#   ?set=1                      settings page
# Actions (each answers with an instant return to the main page, so the back button is never needed):
#   ?play=N[&a=K|a=none]  ?stop=1  ?pause=1|0  ?seek=+-S  ?sw=K (audio track)  ?lossless=1|0
#   ?sub=ID|next|none           subtitle track (ID from the status JSON "subs"; ub820sub.sh does the switch)
#   ?st=1                       status as JSON (polled by the page)
#   ?d=R.i.j                    browse: source R (0 = first of USB + mounted NAS shares), then entry i, j ... (index paths)
#   ?ls=r | ?ls=R.i.j           plain-text listing for the on-TV library page: "T<TAB>title" then "d|f<TAB>name" lines
#   ?rp=R.i.j                   text/plain: the file path behind that index path (files only)
#   ?pp=R.i.j[&a=K|a=none][&x=L] play that file   ?fi=R.i.j  its streams
# 2026-11-29 (NAS management, search, A-Z):
# 2026-11-29 (resume points, next episode, skip-time display; native-access/player/resume.md):
#   ?pp=R.i.j&rs=1|0            resume from the stored point / from the beginning (no rs + a stored point = choice page)
#   ?cw=ID[&rs=1|0]  ?cwdel=ID  "Continue watching" entry ID (cksum of the path, from the store) / forget it
#   ?rq=R.i.j[&x=L]  ?cp=ID     text/plain "pos<TAB>path" for the admin panel (pos empty = no resume point)
#   ?next=1                     play the next episode now (/tmp/ub820run.next)   ?nx=1|0  answer the end-of-file prompt
#   ?seekto=S                   absolute seek (ub820keys sends the target it already showed on the TV)
#   ?q=TEXT                     search page (names of folders + video files, all sources, from a cached index)
#   ?s=TEXT                     text/plain search for the on-TV panel: "k<TAB>R.i.j<TAB>L<TAB>name<TAB>where" lines
#   &x=L on ?pp / ?d / ?rp      index line L (from a search): the path must still match it, else the index is rebuilt
#   ?idx=1                      rebuild the search index        sh media --index [-f] [MOUNT...]  (nasmount.sh calls it)
#   ?set=1[&ed=N|new][&sh=N][&t=N]  settings: edit server N / choose its shares / test it
#   ?nas=mount|umount|del&n=N  ?nas=reconnect   POST ?nas=save (server form)  POST ?nas=pick&n=N (share ticks)
# Only numeric index paths come from the request; file names never do. NAS settings: /conf/ub820media.conf (root-only),
# several servers (see nasmount.sh); passwords are never shown. NAS shares are mounted read-only by nasmount.sh:
# NFS (default) or SMB (smbfs) per server; an NFS share falls back to SMB when the server has an SMB login (2026-11-30).
#   ?nas=proto&n=N&pr=nfs|smb  switch protocol   ?nas=forget&n=N  drop the SMB login   ?nas=unshare&n=N&i=K  drop share K
#   POST ?wreg=1 (wc=GB|US|DE|JP|DEF)  Wi-Fi region (2026-12-03): handed to the admin panel CGI's action=wifiregion
BB=/bin/busybox; BIN=${UB820_BIN:-/tmp}; MNT=/tmp/usbro; ME=/cgi-bin/media
export LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib
Q="$QUERY_STRING"
# music player (2026-11-30, findings/music-player.md): ?mu=1 is the Music page (below, same nav and styles as Video);
# every other ?mu=... request is its JSON API in ub820music.sh (findings/ui-video-music.md)
MUQ=$(printf '&%s' "$Q" | $BB sed -n 's/.*&mu=\([0-9a-z]*\).*/\1/p' | $BB head -n 1)
[ -n "$MUQ" ] && [ "$MUQ" != 1 ] && [ -r $BIN/ub820music.sh ] && exec $BB sh $BIN/ub820music.sh cgi
num(){ printf '%s' "$Q" | $BB sed -n "s/.*\(^\|&\)$1=\([0-9][0-9]*\).*/\2/p" | $BB head -c 4; }
P=$(num play); I=$(num info); A=$(num a); printf '%s' "$Q" | $BB grep -q 'a=none' && A=none
STOP=$(printf '%s' "$Q" | $BB grep -c 'stop=1'); SW=$(num sw); SET=$(num set); ST=$(num st)
SEEK=$(printf '%s' "$Q" | $BB sed -n 's/.*seek=\(-\{0,1\}[0-9][0-9]*\).*/\1/p' | $BB head -c 6)
PAUSE=$(printf '%s' "$Q" | $BB sed -n 's/.*pause=\([01]\).*/\1/p')
LLQ=$(printf '%s' "$Q" | $BB sed -n 's/.*lossless=\([012]\).*/\1/p')
ipath(){ printf '%s' "$Q" | $BB sed -n "s/.*\(^\|&\)$1=\([0-9][0-9.]*\).*/\2/p" | $BB head -c 80; }
DQ=$(ipath d); PPQ=$(ipath pp); FIQ=$(ipath fi); NASQ=$(printf '%s' "$Q" | $BB sed -n 's/.*nas=\([a-z]*\).*/\1/p')
EQ=$(num e); CONF=/conf/ub820media.conf; TAB='	'
[ -d $MNT ] || $BB mkdir -p $MNT
$BB grep -q " $MNT " /proc/mounts || $BB mount -o ro /dev/sda1 $MNT 2>/dev/null
file_n(){ $BB ls -1 $MNT 2>/dev/null | $BB sed -n "$(( $1 + 1 ))p"; }
# ---- library: sources = USB stick + mounted NAS shares; entries = folders + video files (sorted, hidden/@ skipped)
# 2026-11-29: a share that a 2nd server mounts at /tmp/nas/<server>/<share> is labelled "<share> (<server>)"
# 2026-11-30: shares called Music belong to the Music player (the same rule as ub820music.sh roots()), not to Video
MUSRE='^/tmp/nas/(.*/)?[Mm][Uu][Ss][Ii][Cc]$'
roots(){ $BB grep -q " $MNT " /proc/mounts && printf 'USB\t%s\n' "$MNT"
  $BB awk -v mre="$MUSRE" '($3 == "fuse" || $3 ~ /^nfs/) && index($2, "/tmp/nas/") == 1 && $2 !~ mre {print $2}' /proc/mounts | $BB sort | while IFS= read -r m; do
    r=${m#/tmp/nas/}; case "$r" in */*) r="${r#*/} (${r%%/*})";; esac; printf '%s\t%s\n' "$r" "$m"; done; }
# ENTAWK: THE classifier of one "ls -1F" line ("d<TAB>name" / "f<TAB>name" / ""). entries() and the search index
# (ls -1RF) both use it, so index paths from a search are the same as browsing.
ENTAWK='function ent(l,  n, x) { if (l ~ /^[.@]/) return ""; if (l ~ /\/$/) return "d\t" substr(l, 1, length(l) - 1)
  n = l; sub(/[*|=@]$/, "", n); x = tolower(n); sub(/.*\./, "", x)
  if (x ~ /^(mkv|mp4|m4v|mov|m2ts|mts|ts|avi|wmv|asf|mpg|mpeg|vob|webm|flv|ogv|ogm|wtv|divx|3gp|m2v|h264|264|hevc|265)$/) return "f\t" n
  return "" }'
entries(){ $BB ls -1F "$1" 2>/dev/null | $BB awk "$ENTAWK"' { e = ent($0); if (e != "") print e }'; }
# resolve R.i.j -> RP (path), RN (display trail "A / B"), RK (d|f); index paths only
resolve(){ case "$1" in ""|*[!0-9.]*|.*|*..*) return 1;; esac
  local r rest e oifs; r=${1%%.*}; rest=${1#"$r"}; rest=${rest#.}
  e=$(roots | $BB sed -n "$((r + 1))p"); [ -n "$e" ] || return 1
  RN=${e%%"$TAB"*}; RP=${e#*"$TAB"}; RK=d
  oifs=$IFS; IFS=.
  for i in $rest; do IFS=$oifs; [ "$RK" = d ] || return 1
    e=$(entries "$RP" | $BB sed -n "$((i + 1))p"); [ -n "$e" ] || return 1
    RK=${e%%"$TAB"*}; e=${e#*"$TAB"}; RP="$RP/$e"; RN="$RN / $e"; IFS=.; done
  IFS=$oifs; return 0; }
esc(){ printf '%s' "$1" | $BB sed 's/&/\&amp;/g; s/</\&lt;/g; s/>/\&gt;/g; s/"/\&quot;/g'; }
jesc(){ printf '%s' "$1" | $BB sed 's/\\/\\\\/g; s/"/\\"/g' | $BB tr -d '\n\r'; }
playing(){ $BB pidof ub820play >/dev/null; }
ctl(){ [ -p /tmp/ub820play.ctl ] && { echo "$1" > /tmp/ub820play.ctl & }; }
# stop_play [noh]: stop the session and let ub820run.sh finish by itself (it restores the home after a 4K session);
# noh = a seek restarts at once: tell ub820run to skip the restore. Kill only if it hangs, then restore here.
stop_play(){
  [ -f /tmp/ub820run.prompt ] && echo stop > /tmp/ub820run.answer   # next-episode prompt: stop means stop
  [ "$1" = noh ] && : > /tmp/ub820run.nohome
  ctl stop
  # music session (ub820music.sh, no ub820run.sh): wait for its player to finish the teardown before a film starts
  for n in 1 2 3 4 5 6 7 8 9 10; do $BB pgrep -f 'ub820run.sh' >/dev/null && break; $BB pidof ub820play >/dev/null || break; $BB sleep 1; done
  for n in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do $BB pgrep -f 'ub820run.sh' >/dev/null || return 0; $BB sleep 1; done
  for p in $($BB pgrep -f 'ub820run.sh'); do $BB kill "$p" 2>/dev/null; done
  $BB pidof ub820buf >/dev/null && $BB killall ub820buf 2>/dev/null   # read-ahead buffer (kills its ffmpeg)
  $BB pidof ffmpeg >/dev/null && $BB killall ffmpeg 2>/dev/null
  if [ "$1" != noh ] && $BB grep -q 'route=4k ' /tmp/ub820play.status 2>/dev/null && [ -x $BIN/homerestore ]; then
    $BB sleep 2; $BIN/homerestore >> /tmp/homerestore.log 2>&1; fi
  $BB rm -f /tmp/ub820run.nohome; }
# UB820_UI=1: a UI launch (resume points, next episode); seek restarts pass the running film's value (RUI)
start_play(){ UB820_UI=${RUI:-1} $BB setsid $BB nohup $BB sh $BIN/ub820run.sh "$1" "$2" "$3" "${4:-auto}" > /tmp/ub820run.log 2>&1 < /dev/null & }   # arg 4: subtitles
back(){ printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n'
  printf '<!doctype html><meta http-equiv="refresh" content="0;url=%s"><script>location.replace("%s")</script>' "$ME" "$ME"; exit 0; }

# ---------------- resume points (2026-11-29): the store is written by ub820run.sh (rs_save) only; read here ----------
# /conf/ub820resume: "id<TAB>pos<TAB>dur<TAB>path", newest first. Requests carry only the numeric id (cksum of the path).
RSF=${UB820_RSF:-/conf/ub820resume}
rs_id(){ printf '%s' "$1" | $BB cksum | $BB cut -d' ' -f1; }
rs_pos(){ $BB awk -F "$TAB" -v i="$(rs_id "$1")" -v p="$1" '$1 == i && $4 == p {print $2; exit}' $RSF 2>/dev/null; }
rs_okpath(){ case "$1" in $MNT/*|/tmp/nas/*) [ -f "$1" ];; *) return 1;; esac; }
rs_ent(){ local l f; l=$($BB awk -F "$TAB" -v i="$1" '$1 == i {print $2 "\t" $3 "\t" $4; exit}' $RSF 2>/dev/null); f=${l#*"$TAB"}; f=${f#*"$TAB"}
  [ -n "$l" ] && rs_okpath "$f" && printf '%s\n' "$l"; }
# rs_list N: the newest N entries whose file is there now (looks at 3N lines at most: unmounted shares are skipped)
rs_list(){ $BB head -n $(($1 * 3)) $RSF 2>/dev/null | { n=0; while IFS="$TAB" read -r i p d f; do [ $n -lt $1 ] || break
    rs_okpath "$f" && { printf '%s\t%s\t%s\t%s\n' "$i" "$p" "$d" "$f"; n=$((n+1)); }; done; }; }
rs_del(){ [ -f $RSF ] || return 0; $BB awk -F "$TAB" -v i="$1" '$1 != i' $RSF > /tmp/ub820resume.del &&
  $BB cp /tmp/ub820resume.del $RSF.new && $BB mv -f $RSF.new $RSF; $BB rm -f /tmp/ub820resume.del $RSF.new; }
hms(){ $BB awk -v s="${1:-0}" 'BEGIN{s=int(s); h=int(s/3600); m=int(s%3600/60); x=s%60; if(h) printf "%d:%02d:%02d", h, m, x; else printf "%d:%02d", m, x}'; }
idq(){ printf '%s' "$Q" | $BB sed -n "s/.*\(^\|&\)$1=\([0-9]\{1,10\}\).*/\2/p" | $BB head -n 1; }
RSQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)rs=\([01]\).*/\2/p'); CWQ=$(idq cw); CWD=$(idq cwdel); CPQ=$(idq cp)
# seek target on the TV at once (subovl shows /tmp/ub820osd.seek "target dur dir" while it is fresh)
seek_osd(){ printf '%s %s %s\n' "$1" "${2:-0}" "$3" > /tmp/ub820osd.seek.k && $BB mv -f /tmp/ub820osd.seek.k /tmp/ub820osd.seek; }

# ---------------- search index (2026-11-29) ----------------
# One file per source in /tmp/media.idx/: "i.j<TAB>d|f<TAB>relative/path" (index path WITHOUT the source number, which
# comes from roots() at query time). Built by one "ls -1RF" per source through ENTAWK; <file>.sum = cksum of the
# top-level listing (a new film folder makes the index stale); stale after 6 h too. Never rebuilt while a film
# streams from that source (smbfs is single-threaded: the walk would compete with the film's reads).
IDXD=/tmp/media.idx; SELF=${UB820_MCGI:-/tmp/mediaweb/cgi-bin/media}; NASM=${UB820_NASM:-$BIN/nasmount.sh}
idx_file(){ printf '%s/%s' "$IDXD" "$(printf '%s' "$1" | $BB tr '/ ' '__')"; }
idx_sum(){ $BB ls -1 "$1" 2>/dev/null | $BB cksum | $BB cut -d' ' -f1; }
streaming(){ $BB pidof ub820play >/dev/null || return 1; c=$($BB sed -n 1p /tmp/ub820run.cur 2>/dev/null)
  case "$c" in "$1"/*) return 0;; esac; return 1; }
idx_stale(){ f=$(idx_file "$1"); [ -f "$f" ] || return 0; [ -n "$($BB find "$f" -mmin +360 2>/dev/null)" ] && return 0
  [ "$($BB cat "$f.sum" 2>/dev/null)" = "$(idx_sum "$1")" ] || return 0; return 1; }
idx_busy(){ for l in "$IDXD"/*.lck; do [ -d "$l" ] && kill -0 "$($BB cat "$l/pid" 2>/dev/null)" 2>/dev/null && return 0; done; return 1; }
idx_build(){ m=$1; f=$(idx_file "$m"); $BB mkdir -p "$IDXD"
  if ! $BB mkdir "$f.lck" 2>/dev/null; then p=$($BB cat "$f.lck/pid" 2>/dev/null)
    [ -n "$p" ] && kill -0 "$p" 2>/dev/null && return 0; $BB rm -rf "$f.lck"; $BB mkdir "$f.lck" 2>/dev/null || return 0; fi
  echo $$ > "$f.lck/pid"; sm=$(idx_sum "$m")
  $BB ls -1RF "$m" 2>/dev/null | $BB awk -v root="$m" "$ENTAWK"'
    BEGIN { ip[root] = ""; hdr = 1 }
    hdr && /:$/ { d = substr($0, 1, length($0) - 1); skip = !(d in ip); c = 0; hdr = 0; next }
    /^$/ { hdr = 1; next }
    { hdr = 0; if (skip) next; e = ent($0); if (e == "") next
      k = substr(e, 1, 1); nm = substr(e, 3); p = (ip[d] == "" ? "" : ip[d] ".") c; c++
      if (k == "d") ip[d "/" nm] = p
      print p "\t" k "\t" (d == root ? nm : substr(d, length(root) + 2) "/" nm) }' > "$f.new.$$"
  if $BB grep -qF " $m " /proc/mounts; then $BB mv -f "$f.new.$$" "$f"; echo "$sm" > "$f.sum"; else $BB rm -f "$f.new.$$"; fi
  $BB rm -rf "$f.lck"; }
idx_kick(){ $BB setsid $BB nice -n 19 $BB sh "$SELF" --index "$@" < /dev/null > /dev/null 2>&1 & }
# sh media --index [-f] [MOUNT...]: build those sources (default: every stale source; -f = all of them)
if [ "$1" = --index ]; then shift; force=0; [ "$1" = -f ] && { force=1; shift; }
  if [ $# = 0 ]; then roots > /tmp/media.ri.$$
    while IFS="$TAB" read -r n m; do { [ $force = 1 ] || idx_stale "$m"; } && set -- "$@" "$m"; done < /tmp/media.ri.$$
    $BB rm -f /tmp/media.ri.$$; fi
  # a music share (nasmount.sh kick_index passes newly mounted shares, at boot too): the Music library scan, not this index
  for m in "$@"; do printf '%s\n' "$m" | $BB grep -qE "$MUSRE" || continue
    [ -r $BIN/ub820music.sh ] && $BB setsid $BB sh $BIN/ub820music.sh ensure < /dev/null > /dev/null 2>&1 &
    break; done
  for m in "$@"; do printf '%s\n' "$m" | $BB grep -qE "$MUSRE" && continue
    streaming "$m" && continue; $BB grep -qF " $m " /proc/mounts || continue; idx_build "$m"; done
  exit 0; fi
# search: query -> "k<TAB>R.i.j<TAB>L<TAB>name<TAB>where" (folders first, max 200). Words must all occur in the NAME
# (case-insensitive, fixed strings via ENVIRON, never a regex). Stale sources are rebuilt in the background.
qclean(){ printf '%s' "$1" | $BB tr -cd "A-Za-z0-9 '.,&!()_-" | $BB head -c 40; }
search(){ roots > /tmp/media.rs.$$; i=0; st=""
  while IFS="$TAB" read -r n m; do idx_stale "$m" && ! streaming "$m" && st="$st $m"; done < /tmp/media.rs.$$
  [ -n "$st" ] && ! idx_busy && idx_kick $st
  while IFS="$TAB" read -r n m; do f=$(idx_file "$m")
    [ -f "$f" ] && SQ="$1" $BB awk -F "$TAB" -v r="$i" -v lab="$n" 'BEGIN { c = split(tolower(ENVIRON["SQ"]), w, " ") }
      c { nm = $3; sub(/.*\//, "", nm); l = tolower(nm); for (j = 1; j <= c; j++) if (!index(l, w[j])) next
          wh = $3; if (wh ~ /\//) { sub(/\/[^\/]*$/, "", wh); gsub(/\//, " / ", wh); wh = lab " / " wh } else wh = lab
          print $2 "\t" r "." $1 "\t" FNR "\t" nm "\t" wh }' "$f"
    i=$((i+1)); done < /tmp/media.rs.$$ | $BB sort -t "$TAB" -k1,1 -s | $BB head -n 200
  $BB rm -f /tmp/media.rs.$$; }
# idx_ok PATH L: after resolve PATH (RP set), line L of that source's index must still name the same entry
idx_ok(){ local r rest e m f l; r=${1%%.*}; rest=${1#"$r"}; rest=${rest#.}
  e=$(roots | $BB sed -n "$((r + 1))p"); m=${e#*"$TAB"}; f=$(idx_file "$m"); [ -f "$f" ] || return 1
  l=$($BB sed -n "${2}p" "$f"); [ "${l%%"$TAB"*}" = "$rest" ] || return 1; l=${l#*"$TAB"}; l=${l#*"$TAB"}
  [ "$m/$l" = "$RP" ]; }
XQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)x=\([0-9][0-9]*\).*/\2/p' | $BB head -c 7)
# changed library: rebuild that source's index, tell the user to search again
stale_page(){ e=$(roots | $BB sed -n "$((${1%%.*} + 1))p"); [ -n "$e" ] && idx_kick "${e#*"$TAB"}"
  printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n<!doctype html><meta name="viewport" content="width=device-width,initial-scale=1">'
  printf '<p style="font:16px system-ui;padding:1em">The library changed since that search. The index is being rebuilt: <a href="%s">search again</a> in a minute.</p>' "$ME"; exit 0; }
# url-decode a form/query value (awk; "+" = space)
DECAWK='BEGIN { for (i = 0; i < 256; i++) hx[sprintf("%02X", i)] = i }
function dec(s,  o, i, h) { gsub(/\+/, " ", s); o = ""
  while ((i = index(s, "%")) > 0) { h = toupper(substr(s, i + 1, 2))
    if (h in hx) { o = o substr(s, 1, i - 1) sprintf("%c", hx[h]); s = substr(s, i + 3) } else { o = o substr(s, 1, i); s = substr(s, i + 1) } }
  return o s }'
HAWK='function h(s) { gsub(/&/, "\\&amp;", s); gsub(/</, "\\&lt;", s); gsub(/>/, "\\&gt;", s); gsub(/"/, "\\&quot;", s); return s }'
qval(){ printf '%s' "$Q" | $BB awk -v k="$1" "$DECAWK"' BEGIN { RS = "&" } index($0, k "=") == 1 { print dec(substr($0, length(k) + 2)); exit }'; }
SRQ=$(qval s); WQ=$(qval q)

# ---------------- status JSON ----------------
if [ -n "$ST" ]; then
  printf 'Content-Type: application/json\r\nCache-Control: no-store\r\n\r\n'
  S=$($BB cat /tmp/ub820play.status 2>/dev/null)
  g(){ printf '%s' "$S" | $BB sed -n "s/.*\(^\| \)$1=\([^ ]*\).*/\2/p"; }
  state=$(g state); PZ=false; case "$state" in *-paused) PZ=true; state=${state%-paused};; esac; pos=$(g pos); route=$(g route); au=$(g audio); playing || { [ "$state" = done ] || state=idle; }
  MU=0; [ -f /tmp/ubm/run.pid ] && kill -0 "$($BB cat /tmp/ubm/run.pid)" 2>/dev/null && { MU=1; state=idle; }
  B=$($BB cat /tmp/ub820run.base 2>/dev/null); D=$($BB cat /tmp/ub820run.dur 2>/dev/null)
  T=$($BB awk -v b="${B:-0}" -v p="${pos:-0}" 'BEGIN{printf "%.1f", b+p}')
  F=$($BB sed -n 1p /tmp/ub820run.cur 2>/dev/null); F=${F##*/}; CA=$($BB sed -n 2p /tmp/ub820run.cur 2>/dev/null); [ $MU = 1 ] && F=""
  E=$($BB grep -E 'ub820run: (player exit|subtitles|LOSSLESS)|ERROR' /tmp/ub820run.log 2>/dev/null | $BB tail -1)
  printf '{"state":"%s","music":%s,"t":%s,"dur":%s,"file":"%s","track":"%s","audio":"%s","route":"%s","paused":%s,"last":"%s","tracks":[' \
    "$(jesc "$state")" "$MU" "${T:-0}" "${D:-0}" "$(jesc "$F")" "$(jesc "$CA")" "$(jesc "$au")" "$(jesc "$route")" \
    "$PZ" "$(jesc "$E")"
  c=""; [ -s /tmp/ub820run.tracks ] && while read -r n pid k cod lang; do
    printf '%s{"n":%s,"codec":"%s","lang":"%s"}' "$c" "$n" "$(jesc "$cod")" "$(jesc "$lang")"; c=","; done < /tmp/ub820run.tracks
  # ---- subtitle switching: current choice + tracks (raw fields; the page builds the labels) ----
  printf '],"sub":"%s","subs":[' "$(jesc "$($BB cat /tmp/ub820sub.sel 2>/dev/null)")"
  c=""; [ -s /tmp/ub820run.subtracks ] && playing && while read -r id cod lang kind rest; do
    [ "$kind" = file ] && rest=${rest##*/}
    printf '%s{"id":"%s","codec":"%s","lang":"%s","kind":"%s","title":"%s"}' "$c" "$(jesc "$id")" "$(jesc "$cod")" "$(jesc "$lang")" \
      "$(jesc "$kind")" "$(jesc "$rest")"; c=","; done < /tmp/ub820run.subtracks
  # ---- next episode: its name (button), and the end-of-file prompt text while it counts down ----
  NXF=""; { playing || [ -f /tmp/ub820run.prompt ]; } && NXF=$($BB cat /tmp/ub820run.next 2>/dev/null); NXF=${NXF##*/}
  printf '],"next":"%s","prompt":"%s"}' "$(jesc "${NXF%.*}")" "$(jesc "$($BB head -n 1 /tmp/ub820run.prompt 2>/dev/null)")"; exit 0
fi

# ---------------- on-TV library listing (text/plain, UTF-8) ----------------
LSQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)ls=\([0-9.r]*\).*/\2/p' | $BB head -c 80)
if [ -n "$LSQ" ]; then
  printf 'Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n\r\n'
  # c lines (resume points, 2026-11-29): "c<TAB>id<TAB>pos<TAB>dur<TAB>name", newest first, before the sources
  if [ "$LSQ" = r ]; then printf 'T\tMedia Library\n'
    rs_list 5 | while IFS="$TAB" read -r i p d f; do f=${f##*/}; printf 'c\t%s\t%s\t%s\t%s\n' "$i" "$p" "$d" "${f%.*}"; done; roots | while IFS="$TAB" read -r n p; do printf 'd\t%s\n' "$n"; done
  elif resolve "$LSQ" && [ "$RK" = d ]; then printf 'T\t%s\n' "$RN"; entries "$RP"
  else printf 'E\tnot found\n'; fi
  exit 0
fi
# ?rp=R.i.j: the file path behind an index path (used by the admin panel's media page CGI on this unit)
# (&x=L: from a search; empty answer if the index line no longer matches, and that source is re-indexed)
RPQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)rp=\([0-9.]*\).*/\2/p' | $BB head -c 80)
if [ -n "$RPQ" ]; then printf 'Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n\r\n'
  if resolve "$RPQ" && [ "$RK" = f ] && [ -f "$RP" ]; then
    if [ -n "$XQ" ] && ! idx_ok "$RPQ" "$XQ"; then e=$(roots | $BB sed -n "$((${RPQ%%.*} + 1))p"); idx_kick "${e#*"$TAB"}"
    else printf '%s\n' "$RP"; fi; fi; exit 0; fi
# ?rq=R.i.j[&x=L] / ?cp=ID (admin panel): "pos<TAB>path" (pos empty = no resume point); same checks as ?rp=
RQQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)rq=\([0-9.]*\).*/\2/p' | $BB head -c 80)
if [ -n "$RQQ" ]; then printf 'Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n\r\n'
  if resolve "$RQQ" && [ "$RK" = f ] && [ -f "$RP" ]; then
    if [ -n "$XQ" ] && ! idx_ok "$RQQ" "$XQ"; then e=$(roots | $BB sed -n "$((${RQQ%%.*} + 1))p"); idx_kick "${e#*"$TAB"}"
    else printf '%s\t%s\n' "$(rs_pos "$RP")" "$RP"; fi; fi; exit 0; fi
if [ -n "$CPQ" ]; then printf 'Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n\r\n'
  rs_ent "$CPQ" | $BB awk -F "$TAB" '{print $1 "\t" $3}'; exit 0; fi
# ?s=TEXT: search for the on-TV panel. "T<TAB>summary" then result lines; "I<TAB>indexing" while an index is built
if printf '%s' "$Q" | $BB grep -q '\(^\|&\)s='; then printf 'Content-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\n\r\n'
  sq=$(qclean "$SRQ"); search "$sq" > /tmp/media.sr.$$; idx_busy && printf 'I\tindexing\n'
  printf 'T\t%s results\n' "$($BB grep -c . /tmp/media.sr.$$)"; $BB cat /tmp/media.sr.$$; $BB rm -f /tmp/media.sr.$$; exit 0; fi

# ---------------- actions ----------------
# lossless switch (same flags as the on-TV Media page): /tmp for ub820run.sh, a 0-byte /conf copy for after a reboot.
# 2026-11-30 (G4): three states. 1 = on (ub820.lossless), 0 = off (ub820.lossless.off), 2 = automatic (neither:
# ub820run.sh follows the Setup's Bitstream/PCM choice). The on-TV panel's "Off" removes only the on flag = automatic.
[ "$LLQ" = 1 ] && { $BB rm -f /tmp/ub820.lossless.off /conf/ub820.lossless.off; : > /tmp/ub820.lossless; : > /conf/ub820.lossless; back; }
[ "$LLQ" = 0 ] && { $BB rm -f /tmp/ub820.lossless /conf/ub820.lossless; : > /tmp/ub820.lossless.off; : > /conf/ub820.lossless.off; back; }
[ "$LLQ" = 2 ] && { $BB rm -f /tmp/ub820.lossless /conf/ub820.lossless /tmp/ub820.lossless.off /conf/ub820.lossless.off; back; }
if [ "$STOP" -gt 0 ]; then stop_play; back; fi
if [ -n "$SW" ]; then
  L=$($BB sed -n "$((SW+1))p" /tmp/ub820run.tracks 2>/dev/null)
  # seek-polish: the launcher switches (in-session reopen at the current position, else ctl "audio"); detached
  if [ -n "$L" ] && playing; then set -- $L
    if [ -r $BIN/ub820run.sh ]; then $BB setsid $BB sh $BIN/ub820run.sh --aswitch "$2" "$3" > /dev/null 2>> /tmp/ub820run.seek.log < /dev/null &
    else ctl "audio $2 $3"; fi
    $BB sed -i "2s/.*/$SW/" /tmp/ub820run.cur 2>/dev/null   # a later seek keeps this track
    # on-screen feedback, as for the remote's AUDIO key (subovl shows /tmp/ub820osd.msg for 4 s)
    $BB awk -F'\t' -v n="$SW" '$1==n{print $2; exit}' /tmp/ub820run.ainfo > /tmp/ub820osd.msg.k 2>/dev/null && $BB mv /tmp/ub820osd.msg.k /tmp/ub820osd.msg; fi
  back
fi
# ---- subtitle switching: ?sub=ID|next|prev|none (ub820sub.sh: OSD message, info line, extraction) ----
SUBQ=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)sub=\(none\|next\|prev\|x\{0,1\}[0-9][0-9]*\).*/\2/p' | $BB head -c 8)
if [ -n "$SUBQ" ]; then
  playing && [ -r $BIN/ub820sub.sh ] && $BB setsid $BB sh $BIN/ub820sub.sh set "$SUBQ" > /dev/null 2>> /tmp/subovl.log < /dev/null
  back
fi
if [ -n "$PAUSE" ]; then [ "$PAUSE" = 1 ] && ctl pause; [ "$PAUSE" = 0 ] && ctl resume; back; fi
SEEKTO=$(printf '%s' "$Q" | $BB sed -n 's/.*\(^\|&\)seekto=\([0-9][0-9]*\(\.[0-9]\)\{0,1\}\).*/\2/p' | $BB head -c 8)
if { [ -n "$SEEK" ] || [ -n "$SEEKTO" ]; } && [ -f /tmp/ub820run.cur ]; then
  CF=$($BB sed -n 1p /tmp/ub820run.cur); CA=$($BB sed -n 2p /tmp/ub820run.cur)
  B=$($BB cat /tmp/ub820run.base 2>/dev/null); POS=$($BB sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status)
  D=$($BB cat /tmp/ub820run.dur 2>/dev/null)
  NP=$($BB awk -v b="${B:-0}" -v p="${POS:-0}" -v d="${SEEK:-0}" -v t="$SEEKTO" -v e="${D:-0}" 'BEGIN{x=(t!="")?t:b+p+d; if(e>0 && x>e-10) x=e-10; if(x<0)x=0; printf "%.1f", x}')
  CS=$($BB sed -n 3p /tmp/ub820run.cur)                      # the subtitle choice survives the seek restart
  # 2026-11-29: target on the TV now (ub820keys already wrote it for remote seeks); /tmp/ub820run.seek = "a seek, not
  # a stop" for the launcher's resume store; the restart keeps the running film's UI flag
  seek_osd "$NP" "$D" "$($BB awk -v b="${B:-0}" -v p="${POS:-0}" -v n="$NP" 'BEGIN{print (n < b + p) ? -1 : 1}')"
  # seek-polish (2026-11-29): in-session seek first (same session and HDMI mode, ~2 s); the classic restart if refused
  if playing && [ -s /tmp/ub820run.seekcmd ] && $BB sh $BIN/ub820run.sh --seek "$NP" 2>> /tmp/ub820run.seek.log; then back; fi
  : > /tmp/ub820run.seek; RUI=$($BB cat /tmp/ub820run.ui 2>/dev/null); RUI=${RUI:-0}
  stop_play noh; $BB rm -f /tmp/ub820run.seek
  start_play "$CF" "${CA:-0}" "$NP" "${CS:-auto}"
  back
fi
if [ -n "$PPQ" ]; then
  if resolve "$PPQ" && [ "$RK" = f ] && [ -f "$RP" ]; then [ -n "$XQ" ] && ! idx_ok "$PPQ" "$XQ" && stale_page "$PPQ"
    RPOS=$(rs_pos "$RP")                               # resume point: ask first (choice page below) unless rs= is given
    if [ -n "$RPOS" ] && [ -z "$RSQ" ]; then CHOICE=pp
    else [ "$RSQ" = 1 ] || RPOS=""; playing && stop_play noh; start_play "$RP" "${A:-0}" "$RPOS"; back; fi
  else back; fi
fi
# ---- Continue watching / next episode / end-of-file prompt (2026-11-29) ----
if [ -n "$CWD" ]; then rs_del "$CWD"; back; fi
if [ -n "$CWQ" ]; then L=$(rs_ent "$CWQ"); [ -n "$L" ] || back
  RPOS=${L%%"$TAB"*}; RP=${L#*"$TAB"}; RP=${RP#*"$TAB"}
  if [ -z "$RSQ" ]; then CHOICE=cw; else [ "$RSQ" = 1 ] || RPOS=""; playing && stop_play noh; start_play "$RP" "${A:-0}" "$RPOS"; back; fi
fi
if [ "$(num next)" = 1 ]; then NX=$($BB cat /tmp/ub820run.next 2>/dev/null)
  if [ -n "$NX" ] && [ -r "$NX" ] && playing; then CA=$($BB sed -n 2p /tmp/ub820run.cur); CS=$($BB sed -n 3p /tmp/ub820run.cur)
    stop_play noh; start_play "$NX" "${CA:-0}" "" "${CS:-auto}"; fi; back; fi
NXQ=$(num nx); if [ -n "$NXQ" ]; then [ -f /tmp/ub820run.prompt ] && { [ "$NXQ" = 1 ] && echo ok || echo stop; } > /tmp/ub820run.answer; back; fi
# ---- NAS management (2026-11-29). All conf edits go through nasmount.sh setconf (validation + atomic rewrite);
# the password travels only through pipes. Mount/unmount run in the background (output: /tmp/nasmount.out, shown on
# the Settings page). Every unmount is refused by nasmount.sh while a film plays.
NQN=$(num n); NSET="$ME?set=1"; NPR=$(printf '&%s' "$Q" | $BB sed -n 's/.*&pr=\(nfs\|smb\).*/\1/p' | $BB head -n 1)
nasbg(){ $BB setsid $BB sh "$NASM" "$@" < /dev/null > /tmp/nasmount.out 2>&1 & }
setmsg(){ printf '%s\n' "$1" > /tmp/media.setmsg; }
goset(){ printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n<!doctype html><meta http-equiv="refresh" content="%s;url=%s"><p style="font:16px system-ui;padding:1em">%s</p>' "${2:-0}" "${3:-$NSET}" "${1:-}"; exit 0; }
PNAME(){ [ "$1" = smb ] && echo SMB || echo NFS; }
case "$NASQ" in
  reconnect) nasbg sync; setmsg "Reconnecting: missing shares are mounted, and shares whose settings changed are mounted again."; goset "Reconnecting..." 3;;
  mount) [ -n "$NQN" ] && nasbg start "$NQN"; setmsg "Mounting the shares of server $NQN..."; goset "Mounting..." 3;;
  umount) [ -n "$NQN" ] && nasbg stop "$NQN"; setmsg "Unmounting the shares of server $NQN..."; goset "Unmounting..." 2;;
  del) if [ -n "$NQN" ]; then r=$(printf 'op=del\nn=%s\n' "$NQN" | $BB sh "$NASM" setconf 2>&1)
         case "$r" in OK*) nasbg sync; setmsg "Server $NQN removed; its shares are unmounted (after playback, if something is playing).";; *) setmsg "Not removed: ${r#ERR }";; esac; fi; goset "" 2;;
  proto) [ -n "$NQN" ] && [ -n "$NPR" ] || goset
    r=$(printf 'op=proto\nn=%s\nproto=%s\n' "$NQN" "$NPR" | $BB sh "$NASM" setconf 2>&1)
    case "$r" in
      OK*) nasbg sync; setmsg "Server $NQN now uses $(PNAME $NPR). Its shares are mounted again with $(PNAME $NPR) (if something is playing: right after it stops).";;
      *"needs a user"*) setmsg "SMB needs the user name and password of an account on the NAS. Enter them below and save."; goset "" 0 "$NSET&ed=$NQN&pr=smb";;
      *) setmsg "Not changed: ${r#ERR }";; esac; goset "" 2;;
  forget) [ -n "$NQN" ] || goset; r=$(printf 'op=forget\nn=%s\n' "$NQN" | $BB sh "$NASM" setconf 2>&1)
    case "$r" in OK*) setmsg "SMB login of server $NQN removed. NFS shares are not affected; there is no SMB fallback any more.";; *) setmsg "Not changed: ${r#ERR }";; esac; goset "" 2;;
  unshare) KI=$(num i); [ -n "$NQN" ] && [ -n "$KI" ] || goset
    SV=$($BB sh "$NASM" servers | $BB awk -F "$TAB" -v n="$NQN" '$1 == n { print $6 }')
    GONE=$(printf '%s\n' "$SV" | $BB awk -v k="$KI" '{ print $k }'); KEEP=$(printf '%s\n' "$SV" | $BB awk -v k="$KI" '{ $k = ""; print }')
    [ -n "$GONE" ] || goset
    r=$(printf 'op=shares\nn=%s\nshares=%s\n' "$NQN" "$KEEP" | $BB sh "$NASM" setconf 2>&1)
    case "$r" in OK*) nasbg sync; setmsg "Stopped using $GONE: it is unmounted (after playback, if something is playing). Add it back with Add or remove shares.";;
      *) setmsg "Not changed: ${r#ERR }";; esac; goset "" 2;;
  save|pick) [ "$REQUEST_METHOD" = POST ] || goset
    BODY=$($BB head -c "${CONTENT_LENGTH:-0}")
    # form -> key=value lines for setconf (allowed keys only; a control character anywhere voids the request).
    # s = SMB share ticks, x = NFS export ticks (full paths; pk=nfs marks the NFS picker), fb = keep an SMB login on NFS
    r=$(printf '%s' "$BODY" | $BB awk -v op="$NASQ" -v nn="$NQN" "$DECAWK"' BEGIN { RS = "&" }
      { e = index($0, "="); if (!e) next; k = substr($0, 1, e - 1); v = dec(substr($0, e + 1)); sub(/\r?\n$/, "", v)
        if (v ~ /[[:cntrl:]]/) bad = 1
        if (k == "s") sh = sh " " v; else if (k == "x") px = px " " v; else if (k == "pk" || k == "fb") G[k] = v
        else if (k == "host" || k == "user" || k == "pass" || k == "name" || k == "shares" || k == "n" || k == "proto" || k == "nfsroot") F[k] = v }
      END { if (op == "pick") { print "op=shares"; print "n=" nn; if (G["pk"] == "nfs") print "paths=" px; else print "shares=" sh }
            else { if (F["proto"] == "nfs" && G["fb"] != "1") { F["user"] = ""; F["pass"] = "" }   # no fallback login wanted
                   print "op=save"; for (k in F) print k "=" F[k] }
            if (bad) print "op=invalid" }' | $BB sh "$NASM" setconf 2>&1)
    case "$r" in
      "OK "*" remount") n=${r#OK }; n=${n%% *}; nasbg restart "$n"; setmsg "Saved server $n and reconnecting its shares. If something is playing they keep the old login: after it stops, press Unmount, then Mount on that server.";;
      OK*) n=${r#OK }; n=${n%% *}; nasbg sync
        if [ "$NASQ" = save ] && [ -z "$($BB sh "$NASM" servers | $BB awk -F "$TAB" -v n="$n" '$1 == n { print $6 }')" ]; then
          setmsg "Saved. Now tick the shares this player should use."; goset "Saved." 0 "$NSET&sh=$n"; fi
        setmsg "Saved. Connecting the selected shares...";;
      *) setmsg "Not saved: ${r#ERR }"
        EDN=$(printf '&%s' "$BODY" | $BB sed -n 's/.*&n=\([1-9]\|new\)\(&.*\)\{0,1\}$/\1/p' | $BB head -n 1)
        [ "$NASQ" = save ] && [ -n "$EDN" ] && goset "" 0 "$NSET&ed=$EDN";; esac
    goset "Saved." 2;;
esac
[ "$(num idx)" = 1 ] && { idx_kick -f; back; }
# music output switch (Settings, Audio): BD LPCM opt-in flags read by ub820music.sh at an album start
MLP=$(num mlp); case "$MLP" in 1) : > /tmp/ub820music.lpcm; : > /conf/ub820music.lpcm; goset;; 0) $BB rm -f /tmp/ub820music.lpcm /conf/ub820music.lpcm; goset;; esac
# Wi-Fi region (2026-12-03): one implementation, the admin panel CGI's action=wifiregion (allowlist, the 2-byte
# /conf/ub820.wifi_country, live apply only while nothing plays). The panel token is read from /conf (root-only) and
# handed over in a 0600 file, never on a command line. Detached, so this page answers before the change can drop the
# Wi-Fi link the request came in on.
if [ "$(num wreg)" = 1 ]; then [ "$REQUEST_METHOD" = POST ] || goset
  WV=$(printf '&%s' "$($BB head -c "${CONTENT_LENGTH:-0}")" | $BB sed -n 's/.*&wc=\([A-Z]*\).*/\1/p' | $BB head -c 3)
  ADMC=/conf/admin-www/cgi-bin/admin; WTK=$($BB tr -cd A-Za-z0-9 < /conf/admin.token 2>/dev/null)
  case "$WV" in GB|US|DE|JP|DEF) ;; *) setmsg "Wi-Fi region: unknown choice, nothing changed."; goset "" 0;; esac
  if [ ! -r $ADMC ] || [ -z "$WTK" ] || ! $BB grep -q 'act" = "wifiregion' $ADMC; then
    setmsg "Wi-Fi region: the admin panel CGI with the Wi-Fi switch is not installed; nothing changed."; goset "" 0; fi
  WF=/tmp/media.wreg.$$; (umask 077; printf 'wc=%s&token=%s' "$WV" "$WTK" > $WF)
  REQUEST_METHOD=POST CONTENT_LENGTH=$($BB wc -c < $WF) QUERY_STRING=action=wifiregion \
    $BB setsid $BB sh -c '"$0" sh "$1" < "$2" > /dev/null 2>&1; "$0" rm -f "$2"' $BB $ADMC $WF < /dev/null > /dev/null 2>&1 &
  [ "$WV" = DEF ] && WV="Default (not managed)"
  setmsg "Wi-Fi region $WV saved. It is applied now if nothing plays (the Wi-Fi link may drop for a few seconds), otherwise when playback stops."
  goset "Applying the Wi-Fi region..." 12
fi
# a folder opened from a search hit (?d=R.i.j&x=L) must still be the indexed one (checked before any page output)
if [ -n "$DQ" ] && [ -n "$XQ" ] && resolve "$DQ" && [ "$RK" = d ] && ! idx_ok "$DQ" "$XQ"; then stale_page "$DQ"; fi
if [ -n "$P" ]; then
  F=$(file_n "$P")
  if [ -n "$F" ] && [ -f "$MNT/$F" ]; then playing && stop_play noh; start_play "$MNT/$F" "${A:-0}" ""; fi
  back
fi

# ---------------- pages ----------------
# 2026-11-30 (findings/ui-video-music.md): two sections, Video and Music, plus Settings: one head, one nav, one stylesheet.
# Both sections use the same pieces: the Now playing card (.np: picture box, title, subtitle, progress bar, time, controls),
# cards, list rows, buttons, and a Library card at the bottom (scan status + rebuild).
PG=vid; [ -n "$SET" ] && PG=set; [ "$MUQ" = 1 ] && PG=mus
case $PG in vid) PT=Video;; mus) PT=Music;; *) PT=Settings;; esac
printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n'
printf '<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>UB820 %s</title>' "$PT"
cat <<'EOF'
<style>
:root{--bg:#111418;--card:#1b2027;--fg:#e8ecf1;--mut:#9aa6b2;--acc:#3d8bfd;--bd:#2a313b;--on:#2e9d5a;--bad:#c0392b}
@media (prefers-color-scheme: light){:root{--bg:#f3f5f8;--card:#fff;--fg:#14181d;--mut:#5c6773;--acc:#0b63ce;--bd:#d9dee5}}
*{box-sizing:border-box}body{font:16px/1.4 system-ui,sans-serif;margin:0;background:var(--bg);color:var(--fg)}
nav{position:sticky;top:0;display:flex;gap:.3em;padding:.6em;background:var(--card);border-bottom:1px solid var(--bd);z-index:3}
nav a{padding:.45em .9em;border-radius:8px;color:var(--fg);text-decoration:none;font-weight:600}nav a.on{background:var(--acc);color:#fff}
main{max-width:64em;margin:0 auto;padding:.8em}
.card{background:var(--card);border:1px solid var(--bd);border-radius:12px;padding:1em;margin:0 0 1em}
h2{font-size:1.05em;margin:0 0 .6em;color:var(--mut);text-transform:uppercase;letter-spacing:.05em}
.b{display:inline-block;min-width:2.8em;text-align:center;padding:.5em .8em;margin:.15em;background:var(--acc);color:#fff;border:0;border-radius:8px;font:inherit;font-weight:600;text-decoration:none;cursor:pointer}
.b.g{background:transparent;color:var(--fg);border:1px solid var(--bd)}.b.on{background:var(--on);color:#fff;border-color:var(--on)}.b.r{background:var(--bad);color:#fff}
.b.sm{min-width:0;padding:.3em .7em;font-size:.9em}
ol{margin:0;padding:0;list-style:none}li{display:flex;align-items:center;gap:.5em;padding:.5em .3em;border-top:1px solid var(--bd);scroll-margin-top:7em}
li:first-child{border-top:0}li a.t,li .t{flex:1;color:var(--fg);text-decoration:none;word-break:break-word}li .n{width:2em;color:var(--mut);text-align:right}
li.cur,li.cur .t{color:var(--acc);font-weight:700}ol.cl li{cursor:pointer}
.mut{color:var(--mut);font-size:.9em}.bar{height:8px;background:var(--bd);border-radius:4px;overflow:hidden;margin:.6em 0;cursor:pointer}
.bar i{display:block;height:100%;background:var(--acc);width:0}
.np{display:flex;gap:1em;align-items:center;flex-wrap:wrap}.np .cv{width:8em;height:8em;flex:none;border-radius:8px;object-fit:cover;background:var(--bd);display:flex;align-items:center;justify-content:center;font-size:2.6em;color:var(--mut)}
.npi{flex:1;min-width:14em}.npt{font-size:1.2em;font-weight:700;word-break:break-word}
pre{white-space:pre-wrap;font-size:12px;color:var(--mut)}
.srv{border-top:1px solid var(--bd);padding:.6em 0}.chip{display:inline-block;padding:.2em .6em;margin:.2em;border-radius:12px;background:#2ecc7133;font-size:.9em}
.chip.off{background:#e74c3c33}.chip.fb{background:#f39c1233}.chip a.x{color:var(--mut);text-decoration:none;margin-left:.3em}.seg{margin:.4em 0}.ck{display:inline-block;min-width:10em;padding:.3em}input{font:inherit;padding:.3em;max-width:100%}
.az{position:sticky;top:3.1em;z-index:1;display:flex;flex-wrap:wrap;gap:.15em;padding:.4em 0;background:var(--card)}
.az a{min-width:1.9em;text-align:center;padding:.3em;border-radius:6px;background:var(--bd);color:var(--fg);text-decoration:none;font-weight:600}
form.sf,.tabs{display:flex;gap:.4em;flex-wrap:wrap;margin:0 0 .6em}form.sf input,.tabs input{flex:1;min-width:10em;border:1px solid var(--bd);border-radius:8px;background:var(--card);color:var(--fg)}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(9em,1fr));gap:.9em}
.al{cursor:pointer;min-width:0}.al img,.al .ph{width:100%;aspect-ratio:1;border-radius:8px;object-fit:cover;background:var(--bd);display:block}
.al .ph{display:flex;align-items:center;justify-content:center;font-size:2.4em;font-weight:700;color:var(--mut)}
.al b{display:block;font-size:.92em;margin-top:.3em;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}.al span{display:block;font-size:.8em;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#alh{display:flex;gap:1em;flex-wrap:wrap;align-items:flex-end}#alh img{width:12em;height:12em;max-width:100%;border-radius:8px;object-fit:cover;background:var(--bd)}
</style></head><body>
EOF
on(){ [ "$PG" = "$1" ] && printf ' class="on"'; }
printf '<nav><a href="%s"%s>Video</a><a href="%s?mu=1"%s>Music</a><a href="%s?set=1"%s>Settings</a></nav><main>' \
  "$ME" "$(on vid)" "$ME" "$(on mus)" "$ME" "$(on set)"

if [ "$PG" = mus ]; then
  # ---- Music (2026-11-30): the page that used to live in ub820music.sh; the data comes from its JSON API (?mu=st|lib|al|...)
  cat <<'EOF'
<div class="card"><h2>Now playing</h2><div class="np"><img class="cv" id="npc" alt=""><div class="npi"><div class="npt" id="npt">Nothing playing</div><div id="npa" class="mut"></div>
<div id="npw" style="display:none"><div class="bar" id="bar"><i id="npb"></i></div><div class="mut" id="npp"></div><div class="mut" id="npn"></div>
<div><button class="b g" onclick="c('prev')">&#9198;</button><button class="b g" onclick="c('back')">-10s</button><button class="b" id="pp" onclick="c('toggle')">Pause</button><button class="b g" onclick="c('fwd')">+30s</button><button class="b g" onclick="c('next')">&#9197;</button>
<button class="b g" id="shb" onclick="c('shuffle')">Shuffle</button><button class="b g" id="rpb" onclick="c('repeat')">Repeat: off</button><button class="b r" onclick="c('stop')">Stop</button></div></div></div></div></div>
<div class="card" id="qc" style="display:none"><h2>Queue</h2><ol class="cl" id="ql"></ol></div>
<div class="card"><h2>Browse</h2><div class="tabs"><button class="b g" id="tA" onclick="view('A')">Albums</button><button class="b g" id="tR" onclick="view('R')">Artists</button>
<button class="b g" onclick="c('all')">Shuffle all</button><input id="fl" placeholder="Filter albums / artists" oninput="draw()"></div>
<div id="lib" class="mut">Loading the library...</div></div>
<div class="card"><h2>Library status</h2><p class="mut" id="ixs">...</p><button class="b g" onclick="c('rescan')">Rescan the music library</button>
<span class="mut">Music output (Dolby Digital / lossless PCM): Settings.</span></div>
</main><script>
var A=[],V='A',AR=null,AL=null,S={},LV=null;function E(s){return String(s==null?"":s).replace(/[&<>"]/g,function(c){return{"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;"}[c]})}
function f(s){s=Math.max(0,Math.floor(s||0));return Math.floor(s/60)+":"+(s%60<10?"0":"")+s%60}
function g(u,cb){var r=new XMLHttpRequest();r.open("GET","/cgi-bin/media?mu="+u+"&_="+Date.now());r.onload=function(){try{cb(JSON.parse(r.responseText))}catch(e){}};r.send()}
function c(x,a){g(x+(a||""),function(){setTimeout(up,400)})}
function cov(a,big){return '/mus/'+(big?'b':'t')+'/'+a+'.jpg'}
function ph(t){return '<div class="ph">'+E((t||"?").charAt(0).toUpperCase())+'</div>'}
function tile(x){return '<div class="al" onclick="alb(\''+x[0]+'\')">'+(x[5]?'<img loading="lazy" src="'+cov(x[0])+'">':ph(x[1]))+'<b>'+E(x[1])+'</b><span>'+E(x[2])+(x[3]?' &middot; '+E(x[3]):'')+'</span></div>'}
function view(v){V=v;AR=null;AL=null;document.getElementById('tA').className='b'+(v=='A'?'':' g');document.getElementById('tR').className='b'+(v=='R'?'':' g');draw()}
function ixmsg(){return S.ix=='nomusic'?S.ixt:(S.ix&&S.ix!='ready'?'The library is being built: '+(S.ixt||'')+'. This page fills in by itself.':'')}
function draw(){var q=document.getElementById('fl').value.toLowerCase(),h='',L=document.getElementById('lib');
if(AL){return}
if(V=='A'||AR!=null){var n=0;h='<div class="grid">';for(var i=0;i<A.length;i++){var x=A[i];if(AR!=null&&x[2]!=AR)continue;if(q&&(x[1]+' '+x[2]).toLowerCase().indexOf(q)<0)continue;if(++n>2000&&!q&&AR==null)break;h+=tile(x)}h+='</div>';
if(AR!=null)h='<p><button class="b g" onclick="view(\'R\')">&laquo; Artists</button> <b>'+E(AR)+'</b></p>'+h;if(!n)h='<p class="mut">'+(A.length?'No albums match.':(ixmsg()||'No albums yet.'))+'</p>'}
else{var m={},o=[];for(var i=0;i<A.length;i++){var a=A[i][2];if(!(a in m)){m[a]=0;o.push(a)}m[a]++}h='<ol class="cl">';for(var i=0;i<o.length;i++){if(q&&o[i].toLowerCase().indexOf(q)<0)continue;h+='<li onclick="art('+i+')"><span class="t">'+E(o[i])+'</span><span class="mut">'+m[o[i]]+' album'+(m[o[i]]>1?'s':'')+'</span></li>'}h+='</ol>';if(!o.length)h='<p class="mut">'+(ixmsg()||'No artists yet.')+'</p>';window._AO=o}
L.innerHTML=h}
function art(i){AR=window._AO[i];draw();scrollTo(0,0)}
function alb(id){var x=null;for(var i=0;i<A.length;i++)if(A[i][0]==id)x=A[i];AL=id;var L=document.getElementById('lib');L.innerHTML='Loading...';
g('al&a='+id,function(t){var h='<p><button class="b g" onclick="AL=null;draw()">&laquo; Back</button></p><div id="alh">'+(x&&x[5]?'<img src="'+cov(id)+'">':'')+'<div><div style="font-size:1.4em;font-weight:700">'+E(x?x[1]:'')+'</div><div class="mut">'+E(x?x[2]:'')+(x&&x[3]?' &middot; '+E(x[3]):'')+' &middot; '+t.length+' tracks</div>'+
'<button class="b" onclick="c(\'play&a='+id+'&k=0\')">&#9654; Play</button><button class="b g" onclick="c(\'shuf&a='+id+'\')">Shuffle</button></div></div><ol class="cl" style="margin-top:.8em">';
for(var i=0;i<t.length;i++)h+='<li onclick="c(\'play&a='+id+'&k='+i+'\')"><span class="n">'+(i+1)+'</span><span class="t">'+E(t[i][0])+(t[i][1]&&x&&t[i][1]!=x[2]?' <span class="mut">'+E(t[i][1])+'</span>':'')+'</span><span class="mut">'+(t[i][2]?f(t[i][2]):'')+'</span></li>';
L.innerHTML=h+'</ol>';scrollTo(0,document.getElementById('lib').offsetTop-60)})}
function up(){g('st',function(j){S=j;var on=j.st&&j.st!='stopped';document.getElementById('npt').textContent=on?(j.title||'...'):'Nothing playing';
document.getElementById('npa').textContent=on?(j.artist||'')+(j.album?' — '+j.album:''):(j.film=='1'?'A film is playing (Video). Starting music stops it.':'');var im=document.getElementById('npc');
if(on&&j.aid){var u=cov(j.aid);if(im.getAttribute('data-a')!=j.aid){im.setAttribute('data-a',j.aid);im.src=u}}else{im.removeAttribute('src');im.removeAttribute('data-a')}
document.getElementById('npw').style.display=on?'':'none';
var p=+j.pos||0,d=+j.dur||0;document.getElementById('npb').style.width=(on&&d>0?Math.min(100,100*p/d):0)+'%';
document.getElementById('npp').textContent=on?(j.st=='paused'?'Paused  ':j.st=='starting'?'Starting...  ':'')+f(p)+(d>0?' / '+f(d):''):'';
document.getElementById('npn').textContent=on&&j.next?'Next: '+j.next:'';var pp=document.getElementById('pp');pp.textContent=j.st=='paused'?'Play':'Pause';
document.getElementById('shb').className='b '+(j.shuffle=='1'?'on':'g');document.getElementById('rpb').className='b '+(j.repeat!='off'?'on':'g');
document.getElementById('rpb').textContent='Repeat: '+(j.repeat||'off');
var q='';for(var i=0;i<(j.q||[]).length;i++){var e=j.q[i];q+='<li class="'+(String(e[0])==j.qi?'cur':'')+'" onclick="c(\'jump&k='+e[0]+'\')"><span class="n">'+(e[0]+1)+'</span><span class="t">'+E(e[1])+' <span class="mut">'+E(e[2])+'</span></span><span class="mut">'+(e[4]?f(e[4]):'')+'</span></li>'}
document.getElementById('ql').innerHTML=q;document.getElementById('qc').style.display=on&&q?'':'none';
var n=(j.ixn||'').split(' ');document.getElementById('ixs').textContent=j.ix=='nomusic'?j.ixt:((n[0]?n[0]+' albums, '+n[1]+' tracks':'Not built yet')+(j.ix&&j.ix!='ready'?' · '+(j.ixt||j.ix):' · up to date'));
var v=(n[3]||'')+(j.ix||'').charAt(0);if(v!=LV){LV=v;lib()}else if(!A.length&&!AL)draw()})}
document.getElementById('bar').onclick=function(e){var d=+S.dur||0;if(d>0)c('seek&k='+Math.floor(d*e.offsetX/this.offsetWidth))};
function lib(){g('lib',function(a){A=a;if(!AL)draw()})}
view('A');up();setInterval(up,2000);
</script></body></html>
EOF
  exit 0
fi

if [ "$PG" = set ]; then
  # ---- NAS servers (2026-11-29: several servers, share picker, test, mount/unmount; passwords never shown)
  # 2026-11-30: per server NFS (default, no login) or SMB; one click switches either way, the SMB login is kept for
  # the NFS->SMB fallback until "Forget"; each share chip shows how it is mounted right now and has its own remove (x).
  printf '<div class="card"><h2>NAS servers</h2>'
  if [ -s /tmp/media.setmsg ]; then printf '<p><b>%s</b></p>' "$(esc "$($BB head -c 300 /tmp/media.setmsg)")"; $BB rm -f /tmp/media.setmsg; fi
  EDQ=$(num ed); printf '%s' "$Q" | $BB grep -q 'ed=new' && EDQ=new; SHQ=$(num sh); TQ=$(num t)
  $BB sh "$NASM" servers > /tmp/media.sv.$$ 2>/dev/null; $BB sh "$NASM" status > /tmp/media.ss.$$ 2>/dev/null
  if [ -n "$EDQ" ]; then   # edit / add form; the login fields show only for SMB, or for NFS with "keep an SMB login"
    L=""; [ "$EDQ" != new ] && L=$($BB awk -F "$TAB" -v n="$EDQ" '$1 == n' /tmp/media.sv.$$)
    printf '%s\n' "$L" | $BB awk -F "$TAB" -v me="$ME" -v ed="$EDQ" -v want="$NPR" "$HAWK"' NR == 1 {
      pr = (want != "") ? want : ($7 != "" ? $7 : "nfs"); root = ($8 != "") ? $8 : "/mnt/user"; fb = ($4 != "")
      printf "<form method=\"post\" action=\"%s?nas=save\" class=\"srv\" id=\"sf\"><b>%s</b><input type=\"hidden\" name=\"n\" value=\"%s\">", me, (ed == "new" ? "Add a NAS server" : "Edit " h($2)), ed
      printf "<p>Name <input name=\"name\" value=\"%s\" size=\"10\" placeholder=\"e.g. unraid\"> <span class=\"mut\">(letters, digits, _ -)</span></p>", h($2)
      printf "<p>Address <input name=\"host\" value=\"%s\" size=\"16\" placeholder=\"192.168.1.10\"></p>", h($3)
      printf "<p><b>Connect with</b><br><label class=\"ck\"><input type=\"radio\" name=\"proto\" value=\"nfs\"%s onchange=\"pt()\"> NFS: recommended, no login needed</label>", (pr == "nfs" ? " checked" : "")
      printf "<label class=\"ck\"><input type=\"radio\" name=\"proto\" value=\"smb\"%s onchange=\"pt()\"> SMB (Windows file sharing): needs a user and password</label></p>", (pr == "smb" ? " checked" : "")
      printf "<div id=\"pn\"><p>NFS folder <input name=\"nfsroot\" value=\"%s\" size=\"16\"> <span class=\"mut\">(the folder that holds the shares; Unraid: /mnt/user. Set for you when you pick shares)</span></p>", h(root)
      printf "<p><label><input type=\"checkbox\" name=\"fb\" value=\"1\"%s onchange=\"pt()\"> Also keep an SMB login, used only if NFS fails</label></p></div>", (fb ? " checked" : "")
      printf "<div id=\"pl\"><p>User <input name=\"user\" value=\"%s\" size=\"10\" autocomplete=\"username\"> Password <input name=\"pass\" type=\"password\" autocomplete=\"new-password\" size=\"14\" placeholder=\"%s\"></p></div>", h($4), ($5 == 1 ? "saved (leave blank to keep)" : "not set")
      if (ed != "new") printf "<p>Shares <input name=\"shares\" value=\"%s\" size=\"24\"> <span class=\"mut\">(separated by spaces; easier: Add or remove shares)</span></p>", h($6)
      printf "<button class=\"b\" type=\"submit\">%s</button> <a class=\"b g\" href=\"%s?set=1\">Cancel</a></form>", (ed == "new" ? "Save, then pick shares" : "Save and connect"), me
      printf "<script>function pt(){var f=document.getElementById(\"sf\"),s=f.querySelector(\"input[name=proto]:checked\").value==\"smb\";"
      printf "document.getElementById(\"pn\").style.display=s?\"none\":\"\";document.getElementById(\"pl\").style.display=(s||f.fb.checked)?\"\":\"none\"}pt()</script>" }'
  fi
  if [ -n "$SHQ" ]; then   # share picker: what the server offers (NFS exports / SMB shares), ticked = in use
    SL=$($BB awk -F "$TAB" -v n="$SHQ" '$1 == n' /tmp/media.sv.$$)
    $BB sh "$NASM" shares "$SHQ" > /tmp/media.sl.$$ 2>&1
    SL="$SL" $BB awk -v me="$ME" -v n="$SHQ" "$HAWK"' BEGIN { split(ENVIRON["SL"], f, "\t"); nm = f[2]; pr = f[7]; root = f[8]; nfs = (pr == "nfs")
        c = split(f[6], a, " "); for (i = 1; i <= c; i++) cur[nfs ? (root == "/" ? "" : root) "/" a[i] : a[i]] = 1 }
      /^ERR / { err = substr($0, 5); next } { L[++nl] = $0 }
      END { printf "<div class=\"srv\"><b>%s on %s</b>", (nfs ? "NFS exports" : "SMB shares"), h(nm)
        if (err != "") { printf "<p style=\"color:#e74c3c\">Could not list them: %s</p><p class=\"mut\">Check the address%s, or type the share names under <a href=\"%s?set=1&ed=%s\">Edit</a>.</p></div>", h(err), (nfs ? " and that NFS is enabled for the shares on the NAS" : ", user and password"), me, n; exit }
        printf "<form method=\"post\" action=\"%s?nas=pick&n=%s\">%s<p class=\"mut\">%d offered. Tick the ones to use (always read-only); untick one to stop using it.</p>", me, n, (nfs ? "<input type=\"hidden\" name=\"pk\" value=\"nfs\">" : ""), nl
        for (i = 1; i <= nl; i++) { s = L[i]; seen[s] = 1; b = s; if (nfs) sub(/.*\//, "", b)
          ok = (b ~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/) && (!nfs || s ~ /^\/[A-Za-z0-9_.\/-]*$/)
          if (ok) printf "<label class=\"ck\"><input type=\"checkbox\" name=\"%s\" value=\"%s\"%s> %s%s</label>", (nfs ? "x" : "s"), h(s), (s in cur ? " checked" : ""), h(b), (nfs ? " <span class=\"mut\">" h(s) "</span>" : "")
          else printf "<label class=\"ck mut\"><input type=\"checkbox\" disabled> %s (name not supported)</label>", h(s) }
        for (s in cur) if (!(s in seen)) printf "<label class=\"ck\"><input type=\"checkbox\" name=\"%s\" value=\"%s\" checked> %s (not offered now)</label>", (nfs ? "x" : "s"), h(s), h(s)
        printf "<p><button class=\"b\" type=\"submit\">Use the ticked shares</button> <a class=\"b g\" href=\"%s?set=1\">Cancel</a></p></form></div>", me }' /tmp/media.sl.$$
    $BB rm -f /tmp/media.sl.$$
  fi
  if [ -n "$TQ" ]; then    # connection test: NFS = list the exports (+ the SMB fallback login if one is kept); SMB = log in
    TL=$($BB awk -F "$TAB" -v n="$TQ" '$1 == n' /tmp/media.sv.$$); TP=$(printf '%s' "$TL" | $BB cut -f7); TU=$(printf '%s' "$TL" | $BB cut -f4)
    tst(){ r=$($BB sh "$NASM" shares "$TQ" "$1" 2>&1)
      case "$r" in ERR*) printf '<p class="srv" style="color:#e74c3c">%s: failed: %s</p>' "$2" "$(esc "${r#ERR }")";;
        *) printf '<p class="srv" style="color:#2ecc71">%s: OK, %s %s.</p>' "$2" "$(printf '%s\n' "$r" | $BB grep -c .)" "$3";; esac; }
    if [ "$TP" = nfs ]; then tst nfs "NFS" "exports offered"; [ -n "$TU" ] && tst smb "SMB fallback login" "shares visible to this account"
    else tst smb "SMB" "shares visible to this account"; fi
  fi
  # the servers, each with its protocol switch, login state and shares (live: mounted with NFS / SMB / fallback / not)
  $BB awk -F "$TAB" -v me="$ME" "$HAWK"' FILENAME == ARGV[1] { st[$1, $2] = $4; ap[$1, $2] = $5; nt[$1, $2] = $7; mp[$1, $2] = $3; next }
    { n = $1; nfs = ($7 != "smb"); P = nfs ? "NFS" : "SMB"
      printf "<div class=\"srv\"><b>%s</b> <span class=\"mut\">%s</span>", h($2), h($3)
      # the protocol switch: the current one is filled, the other one is a link (one click, either way)
      printf "<div class=\"seg\">Connect with "
      if (nfs) printf "<span class=\"b sm\">NFS</span><a class=\"b g sm\" href=\"%s?nas=proto&n=%s&pr=smb\" title=\"Use SMB for this server\">SMB</a></div>", me, n
      else printf "<a class=\"b g sm\" href=\"%s?nas=proto&n=%s&pr=nfs\" title=\"Use NFS for this server\">NFS</a><span class=\"b sm\">SMB</span></div>", me, n
      if (nfs) printf "<p class=\"mut\">NFS from %s, no login. %s</p>", h($8), ($4 != "" ? "SMB login " h($4) " kept: used only if NFS fails. <a href=\"" me "?nas=forget&n=" n "\" onclick=\"return confirm(&#39;Forget the SMB login? Shares then have no SMB fallback.&#39;)\">Forget it</a>" : "No SMB login: no fallback.")
      else printf "<p class=\"mut\">SMB as user %s, password %s. <a href=\"%s?nas=proto&n=%s&pr=nfs\">Switch back to NFS</a> (the login is kept for fallback).</p>", h($4), ($5 == 1 ? "saved" : "none"), me, n
      c = split($6, a, " "); if (!c) printf "<p class=\"mut\">No shares yet: press Add or remove shares.</p>"
      printf "<div>"
      for (i = 1; i <= c; i++) { s = a[i]; k = (n SUBSEP s); m = (k in st) && st[k] == "mounted"; how = ap[k]
        if (!m) { cl = " off"; t = "not mounted" (nt[k] != "" ? ": " nt[k] : "") }
        else if (how == $7) { cl = ""; t = (how == "nfs" ? "NFS" : "SMB") }
        else if (how == "smb") { cl = " fb"; t = "SMB fallback" (nt[k] != "" ? " (" nt[k] ")" : ": switches to NFS at Reconnect") }
        else { cl = " fb"; t = "NFS: switches to SMB at Reconnect" }
        printf "<span class=\"chip%s\" title=\"%s\">%s &middot; %s <a class=\"x\" href=\"%s?nas=unshare&n=%s&i=%d\" title=\"Stop using %s\" onclick=\"return confirm(&#39;Stop using %s? It is unmounted; you can add it back later.&#39;)\">&#x2715;</a></span>", cl, h(mp[k]), h(s), h(t), me, n, i, h(s), h(s) }
      printf "</div><div>"
      printf "<a class=\"b g\" href=\"%s?set=1&sh=%s\">Add or remove shares</a><a class=\"b g\" href=\"%s?set=1&t=%s\">Test</a><a class=\"b g\" href=\"%s?set=1&ed=%s\">Edit</a>", me, n, me, n, me, n
      printf "<a class=\"b g\" href=\"%s?nas=mount&n=%s\">Mount</a><a class=\"b g\" href=\"%s?nas=umount&n=%s\">Unmount</a>", me, n, me, n
      printf "<a class=\"b g\" style=\"color:#e74c3c\" href=\"%s?nas=del&n=%s\" onclick=\"return confirm(&#39;Remove server %s and unmount its shares?&#39;)\">Remove server</a></div></div>", me, n, h($2) }
    END { if (!NR) printf "<p class=\"mut\">No NAS server set up yet.</p>" }' /tmp/media.ss.$$ /tmp/media.sv.$$
  $BB rm -f /tmp/media.sv.$$ /tmp/media.ss.$$
  printf '<p><a class="b" href="?set=1&ed=new">Add a server</a> <a class="b g" href="?nas=reconnect">Reconnect all</a></p>'
  [ -s /tmp/nasmount.out ] && printf '<pre>Last action:\n%s</pre>' "$($BB tail -n 8 /tmp/nasmount.out | $BB sed 's/&/\&amp;/g; s/</\&lt;/g')"
  printf '<p class="mut">Shares are mounted read-only; the player never writes to the NAS. NFS is tried first on NFS servers; with an SMB login kept, a share NFS cannot mount is mounted over SMB instead (amber), and Reconnect moves it back once NFS answers. Settings are stored on the player only (/conf, root-only). Unmounting and protocol changes wait until nothing is playing.</p></div>'
  printf '<div class="card"><h2>Audio</h2>'
  if [ -f /tmp/ub820.lossless ] || [ -f /conf/ub820.lossless ]; then
    printf '<p>Lossless DTS-HD / TrueHD passthrough: <b>ON</b> (always)</p><a class="b g" href="?lossless=2">Automatic</a> <a class="b" href="?lossless=0">Off</a>'
  elif [ -f /tmp/ub820.lossless.off ] || [ -f /conf/ub820.lossless.off ]; then
    printf '<p>Lossless DTS-HD / TrueHD passthrough: <b>off</b> (always). DTS and TrueHD are converted to Dolby Digital 5.1.</p><a class="b g" href="?lossless=2">Automatic</a> <a class="b" href="?lossless=1">Always on</a>'
  else LLS=$($BB sh /tmp/ub820run.sh --llsetup 2>/dev/null)
    case "$LLS" in "1 1 1") LLT="Setup sends DTS and Dolby as Bitstream: <b>on</b>";; "") LLT="Setup not readable: <b>off</b>";;
      *) LLT="Setup DTS / TrueHD / DTS-HD = $(esc "$LLS") (1 = Bitstream, 0 = PCM): on only where 1";; esac
    printf '<p>Lossless DTS-HD / TrueHD passthrough: <b>automatic</b>. %s</p><a class="b" href="?lossless=1">Always on</a> <a class="b" href="?lossless=0">Off</a>' "$LLT"; fi
  printf '<p class="mut">On = TrueHD / Atmos, DTS-HD MA and DTS:X go to the soundbar untouched (confirmed 2026-11-29). Automatic = on when Setup &rarr; Sound &rarr; Digital Audio Output is Bitstream (read-only check at each film start).</p>'
  # music output (moved here from the Music page, 2026-11-30): the same flags ub820music.sh reads at an album start
  if [ -f /tmp/ub820music.lpcm ] || [ -f /conf/ub820music.lpcm ]; then
    printf '<p>Music output: <b>lossless PCM</b> (BD LPCM 48 kHz, experimental). From the next album start.</p><a class="b g" href="?mlp=0">Use Dolby Digital</a></div>'
  else printf '<p>Music output: <b>Dolby Digital 640k</b> (works everywhere). Lossless PCM is experimental: it decodes on the player, but nobody has listened yet.</p><a class="b g" href="?mlp=1">Try lossless PCM</a></div>'; fi
  # Wi-Fi region (2026-12-03): the same file, state and CGI action as the on-TV admin panel row
  WCS=$($BB head -c 2 /conf/ub820.wifi_country 2>/dev/null | $BB tr -cd A-Z0-9)
  WCL=$([ -x $BIN/wlpriv ] && $BIN/wlpriv eth1 cmd GET_COUNTRY 2>/dev/null | $BB sed -n 's/.*"\([A-Z0-9][A-Z0-9]\)".*/\1/p' | $BB head -n 1)
  WJS=$($BB sed -n 1p /tmp/admwifi.state 2>/dev/null | $BB tr -cd 'A-Za-z0-9 '); WJR=${WJS##* }
  case "${WJS%% *}" in waiting) WJT=" &middot; the last change waits for playback to stop";; start|applying) WJT=" &middot; applying...";;
    failed) WJT=" &middot; the last change was not applied now ($WJR); it applies at the next boot";; fallback) WJT=" &middot; the GB patch was refused, US is live";;
    pending) WJT=" &middot; the last change applies at the next boot";; *) WJT="";; esac
  printf '<div class="card"><h2>Wi-Fi region</h2><p>Saved: <b>%s</b> &middot; live: <b>%s</b>%s</p><form method="post" action="%s?wreg=1">' "${WCS:-Default}" "${WCL:-?}" "$WJT" "$ME"
  for c in GB US DE JP DEF; do n=$c; [ $c = DEF ] && n=Default; k="b g"; [ "$c" = "${WCS:-DEF}" ] && k=b
    printf '<button class="%s" type="submit" name="wc" value="%s">%s</button>' "$k" "$c" "$n"; done
  printf '</form><p class="mut">GB = UK rules (Ofcom), 5 GHz channels 36-140 and 149-165; patched into RAM at every boot. US = the driver&#39;s US table, also 149-165. DE = Panasonic&#39;s boot value (no 149-165). JP is untested. Default = not managed: Panasonic&#39;s DE from the next boot. A change applies at once only while nothing plays (YouTube, Netflix, a disc or a film here); the Wi-Fi link can drop for a few seconds, and DE or JP drop a link that is on channel 149-165.</p></div>'
  printf '<div class="card"><h2>TV remote during playback</h2><p class="mut">OK / PLAY / PAUSE = pause &middot; STOP / RETURN / HOME = stop &middot; LEFT / RIGHT = -/+30 s &middot; SKIP / FF / REW = -/+5 min &middot; AUDIO = next audio track &middot; POP-UP MENU = next subtitle track (off, 1, 2 ...) &middot; PLAYBACK INFO = info panel</p></div>'
  printf '</main></body></html>'; exit 0
fi

# now playing (filled by the script below)
cat <<'EOF'
<div class="card" id="np"><h2>Now playing</h2><div class="np"><div class="cv">&#127916;</div><div class="npi"><div class="npt" id="npf">Nothing playing</div><div class="mut" id="nps2"></div>
<div id="npw" style="display:none"><div class="bar"><i id="npb"></i></div></div><div class="mut" id="npt"></div>
<div id="npc" style="margin-top:.5em">
<a class="b g" href="?seek=-300">&laquo; 5m</a><a class="b g" href="?seek=-30">&lsaquo; 30s</a>
<a class="b" id="pp" href="?pause=1">Pause</a>
<a class="b g" href="?seek=30">30s &rsaquo;</a><a class="b g" href="?seek=300">5m &raquo;</a>
<a class="b" style="background:#c0392b" href="?stop=1">Stop</a><a class="b g" id="nxb" href="?next=1" style="display:none">Next episode</a></div>
<div id="npx" style="display:none;margin-top:.5em"><a class="b" href="?nx=1">Play now</a><a class="b g" href="?nx=0">Cancel</a></div>
<div id="npa" style="margin-top:.4em"></div><div id="nps" style="margin-top:.2em"></div><div class="mut" id="npl"></div></div></div></div>
<script>
function f(s){s=Math.max(0,Math.floor(s));var h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;return (h?h+":"+(m<10?"0":""):"")+m+":"+(x<10?"0":"")+x}
function up(){var r=new XMLHttpRequest();r.open("GET","?st=1&_="+Date.now());r.onload=function(){try{var j=JSON.parse(r.responseText)}catch(e){return}
var on=j.state=="playing"||j.state=="prebuffer"||j.state=="draining";document.getElementById("npc").style.display=on?"":"none";document.getElementById("npw").style.display=on?"":"none";
document.getElementById("npf").textContent=on?(j.file||"..."):"Nothing playing";document.getElementById("nps2").textContent=on?(j.route=="4k"?"4K":"HD")+(j.paused?" \u00b7 paused":""):(j.music?"Music is playing (Music). Starting a film stops it.":"");
document.getElementById("npt").textContent=on?(j.paused?"Paused ":"")+f(j.t)+(j.dur>0?" / "+f(j.dur):""):(j.state=="idle"||!j.state||j.music?"":"Stopped ("+j.state+")");
var nb=document.getElementById("nxb");nb.style.display=on&&j.next?"":"none";nb.title=j.next||"";
if(j.prompt)document.getElementById("npt").textContent=j.prompt;document.getElementById("npx").style.display=j.prompt?"":"none";
document.getElementById("npb").style.width=(on&&j.dur>0?Math.min(100,100*j.t/j.dur):0)+"%";
var pp=document.getElementById("pp");pp.textContent=j.paused?"Resume":"Pause";pp.href=j.paused?"?pause=0":"?pause=1";
var a="";if(on&&j.tracks.length>1)for(var i=0;i<j.tracks.length;i++){var t=j.tracks[i];a+='<a class="b g'+(String(t.n)==j.track?' on':'')+'" href="?sw='+t.n+'">Audio '+(t.n+1)+": "+t.codec+(t.lang?" ("+t.lang+")":"")+"</a>"}
document.getElementById("npa").innerHTML=a;
var L={eng:"English",fre:"French",fra:"French",ger:"German",deu:"German",spa:"Spanish",ita:"Italian",dut:"Dutch",nld:"Dutch",por:"Portuguese",swe:"Swedish",nor:"Norwegian",nob:"Norwegian",dan:"Danish",fin:"Finnish",pol:"Polish",rus:"Russian",cze:"Czech",hun:"Hungarian",gre:"Greek",heb:"Hebrew",ara:"Arabic",chi:"Chinese",jpn:"Japanese",kor:"Korean",tur:"Turkish",rum:"Romanian",hrv:"Croatian",slv:"Slovenian",bul:"Bulgarian",ice:"Icelandic"};
var b="",S=j.subs||[];if(on&&S.length){b='<a class="b g'+((j.sub||"none")=="none"?' on':'')+'" href="?sub=none">Subtitles off</a>';
for(var i=0;i<S.length;i++){var t=S[i],n=L[t.lang]||(t.lang&&t.lang!="und"?t.lang:""),k=t.kind=="file"?"file":t.codec=="dvd_subtitle"?"DVD":t.codec=="hdmv_pgs_subtitle"?"PGS":"text";
n=(n||"Track "+(i+1))+(t.kind!="file"&&t.title&&t.title.length<=30?" - "+t.title:"");
b+='<a class="b g'+(t.id==j.sub?' on':'')+'" href="?sub='+t.id+'">Sub '+(i+1)+": "+n.replace(/[<&]/g,"")+" ("+k+")</a>"}}
document.getElementById("nps").innerHTML=b;document.getElementById("npl").textContent=on?"":(j.last||"")};r.send()}
up();setInterval(up,2000);
</script>
EOF

# resume choice (?pp / ?cw with a stored point and no rs=): two buttons
if [ -n "${CHOICE:-}" ]; then
  if [ "$CHOICE" = pp ]; then U="?pp=$PPQ${XQ:+&x=$XQ}${A:+&a=$A}"; else U="?cw=$CWQ${A:+&a=$A}"; fi
  DU=$($BB awk -F "$TAB" -v i="$(rs_id "$RP")" '$1 == i {print $3; exit}' $RSF 2>/dev/null)
  N=${RP##*/}; printf '<div class="card"><h2>Resume</h2><div class="ttl">%s</div><p class="mut">Stopped at %s%s</p>' "$(esc "${N%.*}")" "$(hms "$RPOS")" "$([ "${DU:-0}" -gt 0 ] 2>/dev/null && echo " of $(hms "$DU")")"
  printf '<a class="b" href="%s&rs=1">Resume from %s</a><a class="b g" href="%s&rs=0">Start from the beginning</a></div></main></body></html>' "$U" "$(hms "$RPOS")" "$U"; exit 0
fi
if [ -n "$FIQ" ]; then
  printf '<div class="card"><h2>File</h2>'
  if resolve "$FIQ" && [ "$RK" = f ]; then
    printf '<div class="ttl"><b>%s</b></div><pre>' "$(esc "$RN")"
    $BIN/ffmpeg -hide_banner -i "$RP" 2>&1 | $BB grep -E 'Duration|Stream #' | $BB sed 's/&/\&amp;/g; s/</\&lt;/g'
    printf '</pre>'
    n=0; for t in $($BIN/ffmpeg -hide_banner -i "$RP" 2>&1 | $BB grep 'Stream #.*Audio:' | $BB sed 's/ /_/g'); do
      printf '<a class="b" href="?pp=%s&a=%s">Play, audio %s</a> ' "$FIQ" "$n" "$((n+1))"; n=$((n+1)); done
    printf '<a class="b g" href="?pp=%s&a=none">Play without audio</a> <a class="b g" href="?d=%s">Back to folder</a>' "$FIQ" "${FIQ%.*}"
  else printf '<p>No such file.</p><a class="b g" href="%s">Back to library</a>' "$ME"; fi
  printf '</div></main></body></html>'; exit 0
fi
if [ -n "$I" ]; then
  F=$(file_n "$I")
  printf '<div class="card"><h2>File</h2>'
  if [ -n "$F" ]; then
    printf '<div class="ttl"><b>%s</b></div><pre>' "$(esc "$F")"
    $BIN/ffmpeg -hide_banner -i "$MNT/$F" 2>&1 | $BB grep -E 'Duration|Stream #' | $BB sed 's/&/\&amp;/g; s/</\&lt;/g'
    printf '</pre>'
    n=0; for t in $($BIN/ffmpeg -hide_banner -i "$MNT/$F" 2>&1 | $BB grep 'Stream #.*Audio:' | $BB sed 's/ /_/g'); do
      printf '<a class="b" href="?play=%s&a=%s">Play, audio %s</a> ' "$I" "$n" "$((n+1))"; n=$((n+1)); done
    printf '<a class="b g" href="?play=%s&a=none">Play without audio</a> <a class="b g" href="%s">Back to library</a>' "$I" "$ME"
  else printf '<p>No such file.</p><a class="b g" href="%s">Back to library</a>' "$ME"; fi
  printf '</div></main></body></html>'; exit 0
fi

# search box (library, folders, results)
sbox(){ printf '<form class="sf" action="%s"><input name="q" value="%s" placeholder="Search films, shows, files" type="search"><button class="b" type="submit">Search</button></form>' "$ME" "$(esc "$1")"; }
if [ -n "$WQ" ] || printf '%s' "$Q" | $BB grep -q '\(^\|&\)q='; then
  sq=$(qclean "$WQ"); printf '<div class="card"><h2>Search</h2>'; sbox "$sq"
  if [ -n "$sq" ]; then search "$sq" > /tmp/media.sr.$$; n=$($BB grep -c . /tmp/media.sr.$$)
    idx_busy && printf '<p class="mut">Indexing the library: results may be incomplete; search again in a minute.</p>'
    printf '<p class="mut">%s result%s for &ldquo;%s&rdquo;%s</p><ol>' "$n" "$([ "$n" = 1 ] || echo s)" "$(esc "$sq")" "$([ "$n" -ge 200 ] && echo ' (first 200)')"
    $BB awk -F "$TAB" "$HAWK"' { if ($1 == "d") printf "<li><a class=\"t\" href=\"?d=%s&x=%s\">&#128193; %s <span class=\"mut\">%s</span></a></li>", $2, $3, h($4), h($5)
      else printf "<li><a class=\"t\" href=\"?pp=%s&x=%s\">%s <span class=\"mut\">%s</span></a><a class=\"b g\" href=\"?fi=%s\">Tracks</a><a class=\"b\" href=\"?pp=%s&x=%s\">Play</a></li>", $2, $3, h($4), h($5), $2, $2, $3 }' /tmp/media.sr.$$
    $BB rm -f /tmp/media.sr.$$; printf '</ol>'; fi
  printf '</div></main></body></html>'; exit 0
fi
if [ -n "$DQ" ] && resolve "$DQ" && [ "$RK" = d ]; then
  up=${DQ%.*}; [ "$up" = "$DQ" ] && UPL="$ME" || UPL="?d=$up"
  printf '<div class="card"><h2>%s</h2>' "$(esc "$RN")"; sbox ""; printf '<a class="b g" href="%s">&lsaquo; Up</a>' "$UPL"
  # one awk pass: letter bar (lists over 20 entries; first letter, digits and others = #) + the entries
  # (2026-11-29: "R" lines = the resume store first, so files with a resume point show it)
  { $BB sed 's/^/R\t/' $RSF 2>/dev/null; entries "$RP"; } | $BB awk -F "$TAB" -v dq="$DQ" -v dir="$RP" "$HAWK"' function hm(s) { s = int(s); return (s >= 3600 ? int(s / 3600) ":" sprintf("%02d", int(s % 3600 / 60)) : int(s / 60)) ":" sprintf("%02d", s % 60) }
    $1 == "R" { if (NF >= 5) rp[$5] = $3; next }
    { ne++; k[ne] = $1; n[ne] = $2; c = toupper(substr($2, 1, 1)); if (c !~ /^[A-Z]$/) c = "#"
      L[ne] = c; if (!(c in first)) { first[c] = ne; o[++no] = c } }
    END { if (ne > 20 && no > 1) { printf "<div class=\"az\">"; for (j = 1; j <= no; j++) printf "<a href=\"#L%s\">%s</a>", (o[j] == "#" ? "0" : o[j]), o[j]; printf "</div>" }
      printf "<ol>"
      for (i = 1; i <= ne; i++) { id = (first[L[i]] == i) ? " id=\"L" (L[i] == "#" ? "0" : L[i]) "\"" : ""; p = dq "." (i - 1)
        if (k[i] == "d") printf "<li%s><a class=\"t\" href=\"?d=%s\">&#128193; %s</a></li>", id, p, h(n[i])
        else printf "<li%s><a class=\"t\" href=\"?pp=%s\">%s%s</a><a class=\"b g\" href=\"?fi=%s\">Tracks</a><a class=\"b\" href=\"?pp=%s\">Play</a></li>", id, p, h(n[i]), ((dir "/" n[i]) in rp ? " <span class=\"mut\">&#9655; " hm(rp[dir "/" n[i]]) "</span>" : ""), p, p }
      if (!ne) printf "<li class=\"mut\">No folders or video files here.</li>"
      printf "</ol>" }'
  printf '</div></main></body></html>'; exit 0
fi
# Continue watching (2026-11-29): the newest resume points whose file is reachable now
rs_list 8 > /tmp/media.cw.$$
if [ -s /tmp/media.cw.$$ ]; then printf '<div class="card"><h2>Continue watching</h2><ol>'
  while IFS="$TAB" read -r i p d f; do n=${f##*/}; w=${f%/*}; w=${w##*/}
    printf '<li><a class="t" href="?cw=%s">%s <span class="mut">%s &middot; %s%s</span></a><a class="b" href="?cw=%s&rs=1">Resume</a><a class="b g" href="?cw=%s&rs=0">From start</a><a class="b g" href="?cwdel=%s" title="Forget this resume point">&times;</a></li>' \
      "$i" "$(esc "${n%.*}")" "$(esc "$w")" "$(hms "$p")" "$([ "${d:-0}" -gt 0 ] 2>/dev/null && echo " / $(hms "$d")")" "$i" "$i" "$i"; done < /tmp/media.cw.$$
  printf '</ol></div>'; fi
$BB rm -f /tmp/media.cw.$$
printf '<div class="card"><h2>Browse</h2>'; sbox ""; printf '<ol>'
i=0; roots > /tmp/media.ls.$$
while IFS="$TAB" read -r n p; do
  printf '<li><a class="t" href="?d=%s">&#128193; %s</a></li>' "$i" "$(esc "$n")"; i=$((i+1)); done < /tmp/media.ls.$$
$BB rm -f /tmp/media.ls.$$
[ $i = 0 ] && printf '<li class="mut">No USB stick or NAS share connected (Settings &rarr; NAS).</li>'
printf '</ol></div>'
printf '<div class="card"><h2>Library status</h2><p class="mut">Search index: '
roots | while IFS="$TAB" read -r n m; do f=$(idx_file "$m")
  if [ -f "$f" ]; then printf '%s: %s entries &middot; ' "$(esc "$n")" "$($BB grep -c . "$f")"; else printf '%s: not indexed yet &middot; ' "$(esc "$n")"; fi; done
idx_busy && printf '<b>indexing now</b>' || printf 'up to date'
printf '</p><a class="b g" href="?idx=1">Rebuild the search index</a> <span class="mut">Music shares are in Music.</span></div></main></body></html>'
