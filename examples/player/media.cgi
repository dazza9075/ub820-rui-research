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
# several servers (see nasmount.sh); passwords are never shown. NAS shares are mounted read-only by nasmount.sh (smbfs).
BB=/bin/busybox; BIN=${UB820_BIN:-/tmp}; MNT=/tmp/usbro; ME=/cgi-bin/media
export LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib
Q="$QUERY_STRING"
num(){ printf '%s' "$Q" | $BB sed -n "s/.*\(^\|&\)$1=\([0-9][0-9]*\).*/\2/p" | $BB head -c 4; }
P=$(num play); I=$(num info); A=$(num a); printf '%s' "$Q" | $BB grep -q 'a=none' && A=none
STOP=$(printf '%s' "$Q" | $BB grep -c 'stop=1'); SW=$(num sw); SET=$(num set); ST=$(num st)
SEEK=$(printf '%s' "$Q" | $BB sed -n 's/.*seek=\(-\{0,1\}[0-9][0-9]*\).*/\1/p' | $BB head -c 6)
PAUSE=$(printf '%s' "$Q" | $BB sed -n 's/.*pause=\([01]\).*/\1/p')
LLQ=$(printf '%s' "$Q" | $BB sed -n 's/.*lossless=\([01]\).*/\1/p')
ipath(){ printf '%s' "$Q" | $BB sed -n "s/.*\(^\|&\)$1=\([0-9][0-9.]*\).*/\2/p" | $BB head -c 80; }
DQ=$(ipath d); PPQ=$(ipath pp); FIQ=$(ipath fi); NASQ=$(printf '%s' "$Q" | $BB sed -n 's/.*nas=\([a-z]*\).*/\1/p')
EQ=$(num e); CONF=/conf/ub820media.conf; TAB='	'
[ -d $MNT ] || $BB mkdir -p $MNT
$BB grep -q " $MNT " /proc/mounts || $BB mount -o ro /dev/sda1 $MNT 2>/dev/null
file_n(){ $BB ls -1 $MNT 2>/dev/null | $BB sed -n "$(( $1 + 1 ))p"; }
# ---- library: sources = USB stick + mounted NAS shares; entries = folders + video files (sorted, hidden/@ skipped)
# 2026-11-29: a share that a 2nd server mounts at /tmp/nas/<server>/<share> is labelled "<share> (<server>)"
roots(){ $BB grep -q " $MNT " /proc/mounts && printf 'USB\t%s\n' "$MNT"
  $BB awk '$3 == "fuse" && index($2, "/tmp/nas/") == 1 {print $2}' /proc/mounts | $BB sort | while IFS= read -r m; do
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
  for n in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do $BB pgrep -f 'ub820run.sh' >/dev/null || return 0; $BB sleep 1; done
  for p in $($BB pgrep -f 'ub820run.sh'); do $BB kill "$p" 2>/dev/null; done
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
  for m in "$@"; do streaming "$m" && continue; $BB grep -qF " $m " /proc/mounts || continue; idx_build "$m"; done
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
  B=$($BB cat /tmp/ub820run.base 2>/dev/null); D=$($BB cat /tmp/ub820run.dur 2>/dev/null)
  T=$($BB awk -v b="${B:-0}" -v p="${pos:-0}" 'BEGIN{printf "%.1f", b+p}')
  F=$($BB sed -n 1p /tmp/ub820run.cur 2>/dev/null); F=${F##*/}; CA=$($BB sed -n 2p /tmp/ub820run.cur 2>/dev/null)
  E=$($BB grep -E 'ub820run: (player exit|subtitles|LOSSLESS)|ERROR' /tmp/ub820run.log 2>/dev/null | $BB tail -1)
  printf '{"state":"%s","t":%s,"dur":%s,"file":"%s","track":"%s","audio":"%s","route":"%s","paused":%s,"last":"%s","tracks":[' \
    "$(jesc "$state")" "${T:-0}" "${D:-0}" "$(jesc "$F")" "$(jesc "$CA")" "$(jesc "$au")" "$(jesc "$route")" \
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
[ "$LLQ" = 1 ] && { : > /tmp/ub820.lossless; back; }
[ "$LLQ" = 0 ] && { $BB rm -f /tmp/ub820.lossless; back; }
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
NQN=$(num n); NSET="$ME?set=1"
nasbg(){ $BB setsid $BB sh "$NASM" "$@" < /dev/null > /tmp/nasmount.out 2>&1 & }
setmsg(){ printf '%s\n' "$1" > /tmp/media.setmsg; }
goset(){ printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n<!doctype html><meta http-equiv="refresh" content="%s;url=%s"><p style="font:16px system-ui;padding:1em">%s</p>' "${2:-0}" "$NSET" "${1:-}"; exit 0; }
case "$NASQ" in
  reconnect) nasbg sync; setmsg "Reconnecting: shares that are missing are mounted again."; goset "Reconnecting..." 3;;
  mount) [ -n "$NQN" ] && nasbg start "$NQN"; setmsg "Mounting the shares of server $NQN..."; goset "Mounting..." 3;;
  umount) [ -n "$NQN" ] && nasbg stop "$NQN"; setmsg "Unmounting the shares of server $NQN..."; goset "Unmounting..." 2;;
  del) if [ -n "$NQN" ]; then r=$(printf 'op=del\nn=%s\n' "$NQN" | $BB sh "$NASM" setconf 2>&1)
         case "$r" in OK*) nasbg sync; setmsg "Server $NQN removed.";; *) setmsg "Not removed: ${r#ERR }";; esac; fi; goset "" 2;;
  save|pick) [ "$REQUEST_METHOD" = POST ] || goset
    BODY=$($BB head -c "${CONTENT_LENGTH:-0}")
    # form -> key=value lines for setconf (allowed keys only; a control character anywhere voids the request)
    r=$(printf '%s' "$BODY" | $BB awk -v op="$NASQ" -v nn="$NQN" "$DECAWK"' BEGIN { RS = "&" }
      { e = index($0, "="); if (!e) next; k = substr($0, 1, e - 1); v = dec(substr($0, e + 1)); sub(/\r?\n$/, "", v)
        if (v ~ /[[:cntrl:]]/) bad = 1
        if (k == "s") sh = sh " " v; else if (k == "host" || k == "user" || k == "pass" || k == "name" || k == "shares" || k == "n") F[k] = v }
      END { if (op == "pick") { print "op=shares"; print "n=" nn; print "shares=" sh }
            else { print "op=save"; for (k in F) print k "=" F[k] }
            if (bad) print "op=invalid" }' | $BB sh "$NASM" setconf 2>&1)
    case "$r" in
      "OK "*" remount") n=${r#OK }; n=${n%% *}; nasbg restart "$n"; setmsg "Saved server $n and reconnecting its shares. If a film is playing they keep the old login: after it stops, press Unmount, then Mount on that server.";;
      OK*) nasbg sync; setmsg "Saved. Connecting the selected shares...";;
      *) setmsg "Not saved: ${r#ERR }";; esac
    goset "Saved." 2;;
esac
[ "$(num idx)" = 1 ] && { idx_kick -f; setmsg "Rebuilding the search index (about 30 s)."; goset "" 1; }
# a folder opened from a search hit (?d=R.i.j&x=L) must still be the indexed one (checked before any page output)
if [ -n "$DQ" ] && [ -n "$XQ" ] && resolve "$DQ" && [ "$RK" = d ] && ! idx_ok "$DQ" "$XQ"; then stale_page "$DQ"; fi
if [ -n "$P" ]; then
  F=$(file_n "$P")
  if [ -n "$F" ] && [ -f "$MNT/$F" ]; then playing && stop_play noh; start_play "$MNT/$F" "${A:-0}" ""; fi
  back
fi

# ---------------- pages ----------------
printf 'Content-Type: text/html\r\nCache-Control: no-store\r\n\r\n'
cat <<'EOF'
<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>UB820 Media</title><style>
:root{--bg:#111418;--card:#1b2027;--fg:#e8ecf1;--mut:#9aa6b2;--acc:#3d8bfd;--bd:#2a313b}
@media (prefers-color-scheme: light){:root{--bg:#f3f5f8;--card:#fff;--fg:#14181d;--mut:#5c6773;--acc:#0b63ce;--bd:#d9dee5}}
*{box-sizing:border-box}body{font:16px/1.4 system-ui,sans-serif;margin:0;background:var(--bg);color:var(--fg)}
nav{position:sticky;top:0;display:flex;gap:.3em;padding:.6em;background:var(--card);border-bottom:1px solid var(--bd);z-index:2}
nav a{padding:.45em .9em;border-radius:8px;color:var(--fg);text-decoration:none;font-weight:600}
nav a.on{background:var(--acc);color:#fff}
main{max-width:56em;margin:0 auto;padding:.8em}
.card{background:var(--card);border:1px solid var(--bd);border-radius:12px;padding:1em;margin:0 0 1em}
h2{font-size:1.05em;margin:0 0 .6em;color:var(--mut);text-transform:uppercase;letter-spacing:.05em}
.b{display:inline-block;min-width:3.2em;text-align:center;padding:.55em .8em;margin:.15em;background:var(--acc);color:#fff;border-radius:8px;text-decoration:none;font-weight:600}
.b.g{background:transparent;color:var(--fg);border:1px solid var(--bd)}.b.on{outline:3px solid #fff3}
ol{margin:0;padding:0;list-style:none}li{display:flex;align-items:center;gap:.5em;padding:.5em 0;border-top:1px solid var(--bd)}
li:first-child{border-top:0}li a.t{flex:1;color:var(--fg);text-decoration:none;word-break:break-word}
.mut{color:var(--mut);font-size:.9em}.bar{height:8px;background:var(--bd);border-radius:4px;overflow:hidden;margin:.6em 0}
.bar i{display:block;height:100%;background:var(--acc);width:0}#np .ttl{font-weight:600;word-break:break-word}
pre{white-space:pre-wrap;font-size:12px;color:var(--mut)}
.srv{border-top:1px solid var(--bd);padding:.6em 0}.chip{display:inline-block;padding:.2em .6em;margin:.2em;border-radius:12px;background:#2ecc7133;font-size:.9em}
.chip.off{background:#e74c3c33}.ck{display:inline-block;min-width:10em;padding:.3em}input{font:inherit;padding:.3em;max-width:100%}
.az{position:sticky;top:3.1em;z-index:1;display:flex;flex-wrap:wrap;gap:.15em;padding:.4em 0;background:var(--card)}
.az a{min-width:1.9em;text-align:center;padding:.3em;border-radius:6px;background:var(--bd);color:var(--fg);text-decoration:none;font-weight:600}
li{scroll-margin-top:7em}form.sf{display:flex;gap:.4em;margin:0 0 .6em}form.sf input{flex:1}
</style></head><body>
EOF
PG=lib; [ -n "$SET" ] && PG=set; [ -n "$I" ] && PG=lib
on(){ [ "$PG" = "$1" ] && printf ' class="on"'; }
printf '<nav><a href="%s"%s>Library</a><a href="%s#np"%s>Now playing</a><a href="%s?set=1"%s>Settings</a></nav><main>' \
  "$ME" "$(on lib)" "$ME" "" "$ME" "$(on set)"

if [ "$PG" = set ]; then
  # ---- NAS servers (2026-11-29: several servers, share picker, test, mount/unmount; passwords never shown)
  printf '<div class="card"><h2>NAS servers</h2>'
  if [ -s /tmp/media.setmsg ]; then printf '<p><b>%s</b></p>' "$(esc "$($BB head -c 300 /tmp/media.setmsg)")"; $BB rm -f /tmp/media.setmsg; fi
  EDQ=$(num ed); printf '%s' "$Q" | $BB grep -q 'ed=new' && EDQ=new; SHQ=$(num sh); TQ=$(num t)
  $BB sh "$NASM" servers > /tmp/media.sv.$$ 2>/dev/null; $BB sh "$NASM" status > /tmp/media.ss.$$ 2>/dev/null
  if [ -n "$EDQ" ]; then   # edit / add form
    L=""; [ "$EDQ" != new ] && L=$($BB awk -F "$TAB" -v n="$EDQ" '$1 == n' /tmp/media.sv.$$)
    printf '%s\n' "$L" | $BB awk -F "$TAB" -v me="$ME" -v ed="$EDQ" "$HAWK"' NR == 1 {
      printf "<form method=\"post\" action=\"%s?nas=save\" class=\"srv\"><b>%s</b><input type=\"hidden\" name=\"n\" value=\"%s\">", me, (ed == "new" ? "Add a server" : "Edit server " ed), ed
      printf "<p>Name <input name=\"name\" value=\"%s\" size=\"10\"> <span class=\"mut\">(letters, digits, _ -)</span></p>", h($2)
      printf "<p>Server <input name=\"host\" value=\"%s\" size=\"16\" placeholder=\"192.168.1.10\"> User <input name=\"user\" value=\"%s\" size=\"10\"></p>", h($3), h($4)
      printf "<p>Password <input name=\"pass\" type=\"password\" autocomplete=\"new-password\" size=\"14\" placeholder=\"%s\"></p>", ($5 == 1 ? "saved (leave blank to keep)" : "not set")
      printf "<p>Shares <input name=\"shares\" value=\"%s\" size=\"24\"> <span class=\"mut\">(separated by spaces; or save, then Choose shares)</span></p>", h($6)
      printf "<button class=\"b\" type=\"submit\">Save and connect</button> <a class=\"b g\" href=\"%s?set=1\">Cancel</a></form>", me }'
  fi
  if [ -n "$SHQ" ]; then   # share picker: what the server offers this account, ticked = mounted
    CUR=$($BB awk -F "$TAB" -v n="$SHQ" '$1 == n { print $6 }' /tmp/media.sv.$$)
    $BB sh "$NASM" shares "$SHQ" > /tmp/media.sl.$$ 2>&1
    CUR="$CUR" $BB awk -v me="$ME" -v n="$SHQ" "$HAWK"' BEGIN { c = split(ENVIRON["CUR"], a, " "); for (i = 1; i <= c; i++) cur[a[i]] = 1 }
      /^ERR / { err = substr($0, 5); next } { L[++nl] = $0 }
      END { printf "<div class=\"srv\"><b>Shares on server %s</b>", n
        if (err != "") { printf "<p style=\"color:#e74c3c\">Could not list the shares: %s</p></div>", h(err); exit }
        printf "<form method=\"post\" action=\"%s?nas=pick&n=%s\"><p class=\"mut\">%d visible to this account. Tick the ones to mount (read-only).</p>", me, n, nl
        for (i = 1; i <= nl; i++) { s = L[i]; ok = (s ~ /^[A-Za-z0-9_][A-Za-z0-9_.-]*$/); seen[s] = 1
          if (ok) printf "<label class=\"ck\"><input type=\"checkbox\" name=\"s\" value=\"%s\"%s> %s</label>", h(s), (s in cur ? " checked" : ""), h(s)
          else printf "<label class=\"ck mut\"><input type=\"checkbox\" disabled> %s (name not supported)</label>", h(s) }
        for (s in cur) if (!(s in seen)) printf "<label class=\"ck\"><input type=\"checkbox\" name=\"s\" value=\"%s\" checked> %s (not offered now)</label>", h(s), h(s)
        printf "<p><button class=\"b\" type=\"submit\">Mount the ticked shares</button> <a class=\"b g\" href=\"%s?set=1\">Cancel</a></p></form></div>", me }' /tmp/media.sl.$$
    $BB rm -f /tmp/media.sl.$$
  fi
  if [ -n "$TQ" ]; then    # connection test = log in to IPC$ and list the shares
    r=$($BB sh "$NASM" shares "$TQ" 2>&1)
    case "$r" in ERR*) printf '<p class="srv" style="color:#e74c3c">Server %s: connection failed: %s</p>' "$TQ" "$(esc "${r#ERR }")";;
      *) printf '<p class="srv" style="color:#2ecc71">Server %s: connected and logged in; %s shares visible to this account.</p>' "$TQ" "$(printf '%s\n' "$r" | $BB grep -c .)";; esac
  fi
  # the servers, each with its selected shares and their state
  $BB awk -F "$TAB" -v me="$ME" "$HAWK"' FILENAME == ARGV[1] { st[$1, $2] = $4; mp[$1, $2] = $3; next }
    { n = $1; printf "<div class=\"srv\"><b>%s</b> <span class=\"mut\">server %s &middot; %s &middot; user %s &middot; password %s</span><div>", h($2), n, h($3), h($4), ($5 == 1 ? "saved" : "none")
      c = split($6, a, " "); if (!c) printf "<span class=\"mut\">No shares selected.</span>"
      for (i = 1; i <= c; i++) { s = a[i]; m = ((n, s) in st) && st[n, s] == "mounted"
        printf "<span class=\"chip%s\" title=\"%s\">%s: %s</span>", (m ? "" : " off"), h(mp[n, s]), h(s), (m ? "mounted" : "not mounted") }
      printf "</div><div>"
      printf "<a class=\"b g\" href=\"%s?set=1&sh=%s\">Choose shares</a><a class=\"b g\" href=\"%s?set=1&t=%s\">Test</a><a class=\"b g\" href=\"%s?set=1&ed=%s\">Edit</a>", me, n, me, n, me, n
      printf "<a class=\"b g\" href=\"%s?nas=mount&n=%s\">Mount</a><a class=\"b g\" href=\"%s?nas=umount&n=%s\">Unmount</a>", me, n, me, n
      printf "<a class=\"b g\" style=\"color:#e74c3c\" href=\"%s?nas=del&n=%s\" onclick=\"return confirm(&#39;Remove server %s and unmount its shares?&#39;)\">Remove</a></div></div>", me, n, h($2) }
    END { if (!NR) printf "<p class=\"mut\">No NAS server set up yet.</p>" }' /tmp/media.ss.$$ /tmp/media.sv.$$
  $BB rm -f /tmp/media.sv.$$ /tmp/media.ss.$$
  printf '<p><a class="b" href="?set=1&ed=new">Add a server</a> <a class="b g" href="?nas=reconnect">Reconnect all</a></p>'
  [ -s /tmp/nasmount.out ] && printf '<pre>Last action:\n%s</pre>' "$($BB tail -n 8 /tmp/nasmount.out | $BB sed 's/&/\&amp;/g; s/</\&lt;/g')"
  printf '<p class="mut">Shares are mounted read-only; the player never writes to the NAS. Settings are stored on the player only (/conf, root-only). Unmounting waits until no film is playing.</p></div>'
  # ---- search index
  printf '<div class="card"><h2>Search index</h2><p class="mut">'
  roots | while IFS="$TAB" read -r n m; do f=$(idx_file "$m")
    if [ -f "$f" ]; then printf '%s: %s entries &middot; ' "$(esc "$n")" "$($BB grep -c . "$f")"; else printf '%s: not indexed yet &middot; ' "$(esc "$n")"; fi; done
  idx_busy && printf '<b>indexing now</b>'
  printf '</p><a class="b g" href="?idx=1">Rebuild the index</a></div>'
  printf '<div class="card"><h2>Audio</h2>'
  if [ -f /tmp/ub820.lossless ]; then
    printf '<p>Lossless DTS-HD / TrueHD passthrough: <b>ON</b> (experimental)</p><a class="b" href="?lossless=0">Turn off</a>'
  else printf '<p>Lossless DTS-HD / TrueHD passthrough: <b>off</b>. DTS and TrueHD are converted to Dolby Digital 5.1.</p><a class="b g" href="?lossless=1">Turn on (experimental)</a>'; fi
  printf '<p class="mut">On = TrueHD / Atmos, DTS-HD MA and DTS:X go to the soundbar untouched (confirmed 2026-11-29). Needs Setup &rarr; Sound &rarr; Digital Audio Output = Bitstream.</p></div>'
  printf '<div class="card"><h2>TV remote during playback</h2><p class="mut">OK / PLAY / PAUSE = pause &middot; STOP / RETURN / HOME = stop &middot; LEFT / RIGHT = -/+30 s &middot; SKIP / FF / REW = -/+5 min &middot; AUDIO = next audio track &middot; SUBTITLE = next subtitle track (off, 1, 2 ...)</p></div>'
  printf '</main></body></html>'; exit 0
fi

# now playing (filled by the script below)
cat <<'EOF'
<div class="card" id="np"><h2>Now playing</h2><div class="ttl" id="npf">-</div>
<div class="bar"><i id="npb"></i></div><div class="mut" id="npt">idle</div>
<div id="npc" style="margin-top:.5em">
<a class="b g" href="?seek=-300">&laquo; 5m</a><a class="b g" href="?seek=-30">&lsaquo; 30s</a>
<a class="b" id="pp" href="?pause=1">Pause</a>
<a class="b g" href="?seek=30">30s &rsaquo;</a><a class="b g" href="?seek=300">5m &raquo;</a>
<a class="b" style="background:#c0392b" href="?stop=1">Stop</a><a class="b g" id="nxb" href="?next=1" style="display:none">Next episode</a></div>
<div id="npx" style="display:none;margin-top:.5em"><a class="b" href="?nx=1">Play now</a><a class="b g" href="?nx=0">Cancel</a></div>
<div id="npa" style="margin-top:.4em"></div><div id="nps" style="margin-top:.2em"></div><div class="mut" id="npl"></div></div>
<script>
function f(s){s=Math.max(0,Math.floor(s));var h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;return (h?h+":"+(m<10?"0":""):"")+m+":"+(x<10?"0":"")+x}
function up(){var r=new XMLHttpRequest();r.open("GET","?st=1&_="+Date.now());r.onload=function(){try{var j=JSON.parse(r.responseText)}catch(e){return}
var on=j.state=="playing"||j.state=="prebuffer"||j.state=="draining";document.getElementById("npc").style.display=on?"":"none";
document.getElementById("npf").textContent=j.file||"-";
document.getElementById("npt").textContent=on?(j.paused?"Paused ":"")+f(j.t)+(j.dur>0?" / "+f(j.dur):""):(j.state=="idle"||!j.state?"Nothing playing":"Stopped ("+j.state+")");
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
printf '<div class="card"><h2>Library</h2>'; sbox ""; printf '<ol>'
i=0; roots > /tmp/media.ls.$$
while IFS="$TAB" read -r n p; do
  printf '<li><a class="t" href="?d=%s">&#128193; %s</a></li>' "$i" "$(esc "$n")"; i=$((i+1)); done < /tmp/media.ls.$$
$BB rm -f /tmp/media.ls.$$
[ $i = 0 ] && printf '<li class="mut">No USB stick or NAS share connected (Settings &rarr; NAS).</li>'
printf '</ol></div></main></body></html>'
