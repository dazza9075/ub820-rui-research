#!/bin/busybox sh
# ub820music.sh: music player backend for the UB820 native player (2026-11-30; findings/music-player.md).
#
# Audio path (measured 2026-11-30): vcavsrv only runs its clock with a video stream, so music goes out as a normal
# A/V session on the HD (DIVX) route: a black 720x576 MPEG-2 still (ubm-black.mkv, looped, copied) + the audio,
# with the home/admin UI left drawn on top (no flipclear). ONE continuous pipeline per session ("generation"):
#   feeder loop: one ffmpeg-music per queue entry, decoded to 48 kHz s16 stereo PCM, back to back on one pipe (gapless)
#     | ffmpeg-music: PCM -> AC-3 640k (default) or BD LPCM (opt-in, /tmp|/conf ub820music.lpcm) + the looped still
#     | FIFO -> ub820play --hd (A/V, PID 0x1100)
# Opt-in alternatives: jukebox (/tmp|/conf ub820music.jukebox): no video, 48 kHz s16 PCM -> ub820play --jukebox;
# hi-res (/tmp|/conf ub820music.hires, 2026-12-01, findings/flac-lossless.md): jukebox at each track's own rate and
# depth (44.1-192 kHz, 16/24 bit, bit-exact for lossless files), one 64-byte format header before every track.
# Next / prev / jump / seek / shuffle start a new generation into a new FIFO and hand it to the running player with
# ctl "reopen FIFO G" (same vcavsrv session, no HDMI re-sync). Track positions: the feeder writes a timeline
# tl.G ("queue index<TAB>stream start s<TAB>start offset s") and ub820play's pos is the stream time of generation G.
#
# Usage (device):
#   ub820music.sh index [-f]        build the library (structure ~15 s, then covers, then tags in the background)
#   ub820music.sh play AID [K] [s]  play album AID from its track K (s = 1: shuffled)
#   ub820music.sh playall [s] | playartist N [s]
#   ub820music.sh next|prev|pause|resume|toggle|stop|jump Q|seek S|seekrel +-S|shuffle 0|1|repeat off|all|one
#   ub820music.sh status            key=value lines (now playing)
#   ub820music.sh tv CMD ...        JS module text for the on-TV admin view (admin CGI action music / musicp)
#   ub820music.sh ensure            restore the saved library after a boot (never scans: only Rescan does)
#   ub820music.sh cgi               web remote JSON API (media.cgi hands over every ?mu=... request except the page, mu=1)
# Files: /tmp/ubm (index, queue, state; tmpfs), /tmp/mediaweb/mus/{t,b}/AID.jpg (cover thumbnails, served on :8822),
#        /work/ub820music/lib.tgz (the text index saved in flash, restored at boot; covers are not saved).
# NEVER writes below the music roots (NAS shares are read-only mounts anyway).
BB=/sbin/busybox; [ -x $BB ] || BB=/bin/busybox
BIN=${UB820_BIN:-/tmp}; FFM=${UBM_FF:-$BIN/ffmpeg-music}; PL=$BIN/ub820play; BLACK=${UBM_BLACK:-$BIN/ubm-black.mkv}
D=${UBM_DIR:-/tmp/ubm}; W=${UBM_WEB:-/tmp/mediaweb/mus}; PS=${UBM_SAVE:-/work/ub820music}; PF=$PS/lib.tgz; SELF=$BIN/ub820music.sh; [ -r "$SELF" ] || SELF=$0
export LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib
TAB='	'; CTL=/tmp/ub820play.ctl; PST=/tmp/ub820play.status
$BB mkdir -p $D $W/t $W/b $W/ui 2>/dev/null
# solid-colour images for the TV page (highlight, progress bar background / fill), 8x8 PNG
[ -f $W/ui/pf.png ] || { echo iVBORw0KGgoAAAANSUhEUgAAAAgAAAAICAIAAABLbSncAAAAEUlEQVR42mP4f80BK2IYWhIAQJSFQY3sOe0AAAAASUVORK5CYII= | $BB base64 -d > $W/ui/hl.png
  echo iVBORw0KGgoAAAANSUhEUgAAAAgAAAAICAIAAABLbSncAAAAD0lEQVR42mMIwAEYhpYEAHIhPAETojrKAAAAAElFTkSuQmCC | $BB base64 -d > $W/ui/pb.png
  $BB cp $W/ui/hl.png $W/ui/pf.png; } 2>/dev/null
log(){ echo "$($BB date +%T) $*" >> $D/music.log; }

# ---------------------------------------------------------------- library index
# roots: mounted NAS shares called Music/music (any server, NFS or SMB) + Music/ on the USB stick
roots(){ [ -n "${UBM_ROOTS:-}" ] && { printf '%s\n' $UBM_ROOTS; return; }
  $BB awk '($3 == "fuse" || $3 ~ /^nfs/) && $2 ~ /^\/tmp\/nas\/(.*\/)?[Mm][Uu][Ss][Ii][Cc]$/ {print $2}' /proc/mounts | $BB sort
  # the stick is FAT (case-insensitive): list the folder by its real name, once (testing Music, music and MUSIC found it 3 times)
  $BB grep -q ' /tmp/usbro ' /proc/mounts && for u in /tmp/usbro/[Mm][Uu][Ss][Ii][Cc]; do [ -d "$u" ] && echo "$u"; done; }
# album/track model from paths: <root>/<Artist>/<Album>/[CD1/]NN Title.ext ; cover = folder/cover/front.jpg ...
IXAWK='BEGIN { FS = "\t"; OFS = "\t"; for (i = 1; i < 256; i++) ord[sprintf("%c", i)] = i; nr = split(R, rt, "\n") }
function hsh(s,  i, h) { h = 5381; for (i = 1; i <= length(s); i++) h = (h * 33 + ord[substr(s, i, 1)]) % 2147483629; return h }
function lc(s) { return tolower(s) }
{ p = $0; r = ""; for (i = 1; i <= nr; i++) if (index(p, rt[i] "/") == 1 && length(rt[i]) > length(r)) r = rt[i]
  if (r == "") next; rel = substr(p, length(r) + 2); n = split(rel, c, "/"); f = c[n]
  if (f ~ /^[.@]/) next; x = lc(f); sub(/.*\./, "", x); dir = substr(p, 1, length(p) - length(f) - 1)
  if (x ~ /^(jpg|jpeg|png)$/) { k = lc(f); s = 9
    if (k ~ /^(folder|cover|front)\.(jpg|jpeg|png)$/) s = 1; else if (k ~ /front|cover|folder/ && k !~ /back|inlay|small/) s = 2
    else if (k ~ /^albumart.*large/) s = 3; else if (k ~ /back|inlay|cd|disc|logo|backdrop|banner|fanart|clearart|small|thumb/) s = 8; else s = 5
    if (!(dir in cs) || s < cs[dir]) { cs[dir] = s; cv[dir] = p }; next }
  if (x !~ /^(mp3|flac|m4a|aac|ogg|oga|opus|wav|aif|aiff|wma|mka|mp2|alac)$/) next
  disc = 1; ad = dir; an = (n >= 2) ? c[n - 1] : "Unsorted"; ai = n - 1
  if (n >= 3 && lc(c[n - 1]) ~ /^(cd|disc|disk) ?[0-9]+$/) { t = c[n - 1]; gsub(/[^0-9]/, "", t); disc = t + 0; ad = substr(dir, 1, length(dir) - length(c[n - 1]) - 1); an = c[n - 2]; ai = n - 2 }
  ar = (n >= 3) ? c[1] : ((n == 2) ? c[1] : "Unknown artist")
  if (!(ad in aid)) { yr = ""; al = an
    if (al ~ /^(19|20)[0-9][0-9] *[-.] */) { yr = substr(al, 1, 4); sub(/^[0-9]+ *[-.] */, "", al) }
    else if (al ~ /[([](19|20)[0-9][0-9][])]$/) yr = substr(al, length(al) - 4, 4)
    gsub(/_/, " ", al); a2 = ar; gsub(/_/, " ", a2); sa = lc(a2); sub(/^the /, "", sa)
    aid[ad] = hsh(ad); AL[ad] = al; AR[ad] = a2; YR[ad] = yr; SK[ad] = sa "\001" yr "\001" lc(al); order[++na] = ad }
  nt[ad]++; b = f; sub(/\.[^.]*$/, "", b); tn = 0
  if (b ~ /^[0-9]-[0-9][0-9][ ._-]/) { if (disc == 1) disc = substr(b, 1, 1) + 0; tn = substr(b, 3, 2) + 0; b = substr(b, 5) }
  else if (b ~ /^[0-9][0-9]?[0-9]?[ ._-]/) { t = b; sub(/[^0-9].*/, "", t); tn = t + 0; b = substr(b, length(t) + 1) }
  sub(/^[ ._-]+/, "", b); gsub(/_/, " ", b); if (b == "") b = f
  print aid[ad], sprintf("%03d%03d", disc, tn) lc(f), b, p > TF; ad1[ad] = (ad1[ad] == "") ? p : ad1[ad] }
END { for (i = 1; i <= na; i++) { ad = order[i]; cov = (ad in cv) ? cv[ad] : ""
    if (cov == "") for (d in cv) if (index(d, ad "/") == 1 && (cov == "" || cs[d] < bs)) { cov = cv[d]; bs = cs[d] }
    print SK[ad], aid[ad], AR[ad], AL[ad], YR[ad], nt[ad], cov, ad1[ad] > AF } }'
ix_busy(){ [ -d $D/ix.lck ] && kill -0 "$($BB cat $D/ix.lck/pid 2>/dev/null)" 2>/dev/null; }
# a film plays (ub820run.sh): the background scans wait (the NAS link is the film's)
# 2026-11-30: only the film runner itself ("sh /tmp/ub820run.sh /path/to/film"): a plain "pgrep -f ub820run.sh" also
# matched other processes running that same pgrep (the 2 s TV/web status polls), so scans said "paused" with no film
film_on(){ $BB pgrep -f 'sh /[^ ]*ub820ru[n]\.sh /' >/dev/null 2>&1; }
# 2026-11-30 (ui-video-music.md): ix.state = "key<TAB>text". key: start|folders|covers|tags|paused|ready|nomusic|failed; the
# text is what the TV and the web page show as is. ix.roots = the roots the index was built from (a change = re-index).
ix_state(){ printf '%s\t%s\n' "$1" "$2" > $D/ix.state.$$; $BB mv -f $D/ix.state.$$ $D/ix.state; }
ix_key(){ $BB cut -f1 $D/ix.state 2>/dev/null; }
# fwait TEXT: wait while a film plays, saying so (the scan goes on by itself after the film)
# (5 s steps: a short ub820run.sh call, e.g. --llsetup from the Settings page, must not leave "paused" on screen long)
# 2026-11-30: also paused while a native app or a disc plays video (YouTube = cobalt, a disc = apl_bdv, Prime and the
# other web apps = the stock vcavsrv, while no music session of ours owns it). Prime Video failed while this scan ran:
# its Chrome engine reads the page cache as lost memory and gives up (findings/memory-footprint.md).
app_video_on(){ $BB pidof cobalt apl_bdv >/dev/null && return 0; $BB pidof vcavsrv >/dev/null && ! sess_on; }
fwait(){ while film_on || app_video_on; do ix_state paused "$1 (paused while a film or app plays)"; $BB sleep 5; done; }
index(){
  # the lock (ix.lck/pid) is never free between two runs: a Rescan (-f) writes its own pid into the running scan's lock
  # BEFORE killing it, so a status poll in that moment sees a live scan and starts no second one; a stale lock (dead pid)
  # is replaced, a live one wins (mkdir is the atomic step)
  if ix_busy; then [ "$1" = -f ] || return 0
    p=$($BB cat $D/ix.lck/pid); echo $$ > $D/ix.lck/pid; kill -- -"$p" 2>/dev/null; kill "$p" 2>/dev/null; $BB sleep 1
  elif ! $BB mkdir $D/ix.lck 2>/dev/null; then ix_busy && return 0
    $BB rm -rf $D/ix.lck; $BB mkdir $D/ix.lck 2>/dev/null || return 0; echo $$ > $D/ix.lck/pid
  else echo $$ > $D/ix.lck/pid; fi
  # the lock goes only if it is still ours (a Rescan kills this run and starts a new one with its own lock)
  trap '[ "$($BB cat $D/ix.lck/pid 2>/dev/null)" = "$$" ] && $BB rm -rf $D/ix.lck' EXIT; trap 'exit 143' TERM INT HUP
  R=$(roots); X=$D/ix.$$
  for f in $D/ix.[0-9]*.*; do q=${f#$D/ix.}; q=${q%%.*}; [ -f "$f" ] && ! kill -0 "$q" 2>/dev/null && $BB rm -f "$f"; done   # temp files of killed runs
  if [ -z "$R" ]; then : > $D/albums.tsv; : > $D/tracks.tsv; : > $D/artists.tsv; $BB rm -f $D/ix.stat; : > $D/ix.roots
    ix_state nomusic "No music share is mounted (web remote: Settings, NAS servers)"; return 0; fi
  fwait "Building the album list"; ix_state folders "Building the album list..."; T0=$($BB date +%s)
  for r in $R; do $BB find "$r" -type f 2>/dev/null; done > $X.files
  : > $X.traw; : > $X.araw
  if ! $BB awk -v R="$R" -v TF=$X.traw -v AF=$X.araw "$IXAWK" $X.files; then   # never replace the library with a failed pass
    $BB rm -f $X.*; log "index: the folder scan failed"; ix_state failed "The folder scan failed: try Rescan"; return 1; fi
  # albums.tsv: aid artist album year ntracks cover firsttrack (sorted: artist, year, album)
  $BB sort -t "$TAB" -k1,1 $X.araw | $BB cut -f2- > $X.alb
  # tracks.tsv: aid title path, in album order then disc/track/file name
  $BB awk -F "$TAB" 'NR == FNR { o[$1] = sprintf("%05d", FNR); next } ($1 in o) { print o[$1] "\t" $2 "\t" $1 "\t" $3 "\t" $4 }' \
    $X.alb $X.traw | $BB sort -t "$TAB" -k1,1 -k2,2 | $BB cut -f3- > $X.trk
  $BB mv -f $X.alb $D/albums.tsv; $BB mv -f $X.trk $D/tracks.tsv; $BB rm -f $X.araw $X.traw $X.files
  # artists.tsv: artist, number of albums (album order = artist order)
  $BB awk -F "$TAB" '{ if ($2 != l) { if (l != "") print l "\t" n; l = $2; n = 0 } n++ } END { if (l != "") print l "\t" n }' $D/albums.tsv > $D/artists.tsv
  T1=$($BB date +%s); NA=$($BB grep -c . $D/albums.tsv); NT=$($BB grep -c . $D/tracks.tsv); printf '%s\n' "$R" > $D/ix.roots
  log "index: $NA albums, $NT tracks in $((T1 - T0)) s"; echo "$NA $NT $((T1 - T0)) $T1" > $D/ix.stat; ix_save
  # covers: 240 px thumbnails (folder.jpg & co, else the first track's embedded picture); only the missing ones
  NC=$($BB awk -F "$TAB" -v W=$W/t '{ f = W "/" $1; if ((getline x < (f ".jpg")) < 0 && (getline x < (f ".none")) < 0) n++; close(f ".jpg"); close(f ".none") } END { print n + 0 }' $D/albums.tsv)
  n=0; while IFS="$TAB" read -r a ar al yr nt cov t1; do
    [ -f $W/t/$a.jpg ] || [ -f $W/t/$a.none ] && continue
    n=$((n + 1)); S="$NA albums ready. Album covers $n of $NC"; fwait "$S"; ix_state covers "$S"
    thumb "$a" 240 "$cov" "$t1" $W/t || : > $W/t/$a.none
  done < $D/albums.tsv
  T2=$($BB date +%s); log "index: covers done in $((T2 - T1)) s"
  # tags + durations (~0.25 s a file over smbfs): tags.tsv = path title artist album track date dur
  # tags.v2: tags written before the 2026-11-30 tagread fixes may carry another track's duration: drop them once
  [ -f $D/tags.v2 ] || { : > $D/tags.tsv; : > $D/tags.v2; }
  [ -f $D/tags.tsv ] || : > $D/tags.tsv
  $BB awk -F "$TAB" -v T=$D/tags.tsv 'FILENAME == T { if ($7 > 0) s[$1] = 1; next } !($3 in s) { print $3 }' $D/tags.tsv $D/tracks.tsv > $X.todo
  NN=$($BB grep -c . $X.todo); n=0
  while IFS= read -r p; do n=$((n + 1)); S="$NA albums ready. Track details $n of $NN"; fwait "$S"; [ $((n % 10)) = 1 ] && ix_state tags "$S"
    tagread "$p" ix >> $D/tags.tsv; [ $((n % 500)) = 0 ] && ix_save; done < $X.todo
  $BB rm -f $X.todo; T3=$($BB date +%s); log "index: tags of $NN files in $((T3 - T2)) s"
  ix_state ready "$NA albums, $NT tracks"; echo "$NA $NT $((T1 - T0)) $T1 $((T2 - T1)) $((T3 - T2))" > $D/ix.stat; ix_save; }
# 2026-11-30: no scan at boot any more. The full scan (album list, covers, ~0.25 s a track for tags) ran after every
# boot because the index lived only in tmpfs, and it got in the way of the native apps. Now the text index is saved in
# flash (ix_save: after the album list, every 500 tags, at the end) and restored by the first ix_ensure after a boot.
# Only Rescan (TV: YELLOW, web: Settings) scans; it re-reads the folders and covers but only the tags of new files.
# Cover thumbnails (3.5 MB) do not fit in /work: after a reboot the albums have no artwork until a Rescan (the
# now-playing cover is still made on demand).
# ix_save: albums/tracks/artists/tags + roots/stat as one gzip tar (~300 KB), X.new + mv; skipped when /work is short
ix_save(){ $BB mkdir -p $PS 2>/dev/null || return 0
  fr=$($BB df -k $PS 2>/dev/null | $BB awk 'END { print $4 }'); [ "${fr:-0}" -gt 800 ] || { log "save: only ${fr} KB free in flash, library not saved"; return 0; }
  set --; for f in albums.tsv tracks.tsv artists.tsv tags.tsv tags.v2 ix.roots ix.stat; do [ -f $D/$f ] && set -- "$@" $f; done
  [ $# -gt 0 ] || return 0
  if ( cd $D && $BB tar -cf - "$@" ) | $BB gzip -c > $PF.new && [ -s $PF.new ]; then $BB mv -f $PF.new $PF; else $BB rm -f $PF.new; log "save: failed"; fi; }
# ix_restore: put the saved library back (once per boot; mkdir lock, the TV and web polls call this too)
ix_restore(){ [ -s $PF ] || return 1; $BB mkdir $D/rs.lck 2>/dev/null || return 0
  if $BB gzip -dc $PF | ( cd $D && $BB tar -xf - ) && [ -s $D/albums.tsv ]; then set -- $($BB cat $D/ix.stat 2>/dev/null)
    ix_state ready "${1:-0} albums, ${2:-0} tracks (saved library: Rescan to update)"; log "restore: saved library, ${1:-0} albums"; r=0
  else log "restore: failed"; r=1; fi
  $BB rmdir $D/rs.lck; return $r; }
# ix_ensure: the first call after a boot restores the saved library; it never starts a scan
ix_ensure(){ [ -f $D/ix.state ] && return 0; ix_busy && return 0
  ix_restore || ix_state nomusic "No music library yet: press Rescan (YELLOW on the TV) to build it"; }
# thumb AID SIZE COVER FIRSTTRACK OUTDIR
thumb(){ for s in "$3" "$4"; do [ -n "$s" ] && [ -r "$s" ] || continue
    $BB nice -n 19 $FFM -nostdin -v error -i "$s" -map 0:v:0 -frames:v 1 \
      -vf "scale=$2:$2:force_original_aspect_ratio=decrease,pad=$2:$2:(ow-iw)/2:(oh-ih)/2:color=0x202020" \
      -q:v 4 -f mjpeg -y "$5/$1.jpg.tmp" < /dev/null 2>/dev/null && [ -s "$5/$1.jpg.tmp" ] && { $BB mv -f "$5/$1.jpg.tmp" "$5/$1.jpg"; return 0; }
  done; $BB rm -f "$5/$1.jpg.tmp"; return 1; }
# tagread PATH TAG -> one tags.tsv line (TAG names the scratch file: the indexer and qdur run at the same time) (title artist album track date dur; tabs/newlines removed)
# (2026-11-30: the Duration line is read at END, after ffmpeg closed its output; BEGIN raced ffmpeg and saw an empty
# file, so nearly every duration was 0 and each scan re-read all tags)
# An MP3 without a length header ("Estimating duration from bitrate", 15 of 40 sampled) gets its exact length from a
# packet copy to the null muxer (no decoding; ~750x real time over NFS) ONLY with a third argument "exact" (qdur: the
# queue). 2026-11-30: the background scan keeps the estimate: reading a third of the library end to end after every
# boot kept the page cache churning and made Prime Video give up (findings/memory-footprint.md).
tagread(){ _L=$(tagread1 "$1" "$2")
  if [ "$3" = exact ] && $BB grep -q 'Estimating duration from bitrate' $D/tag.err.$2 2>/dev/null; then
    _x=$($BB nice -n 19 $FFM -nostdin -hide_banner -i "$1" -map 0:a:0 -c copy -f null - < /dev/null 2>&1 | $BB tr '\r' '\n' | $BB sed -n 's/.*time=\([0-9]*\):\([0-9]*\):\([0-9.]*\).*/\1 \2 \3/p' | $BB tail -n 1)
    [ -n "$_x" ] && _L=$(printf '%s\n' "$_L" | $BB awk -F '\t' -v x="$_x" 'BEGIN { OFS = "\t"; split(x, t, " ") } { d = t[1] * 3600 + t[2] * 60 + t[3]; if (d > 0) $7 = int(d + 0.5); print }'); fi
  printf '%s\n' "$_L"; }
# -probesize 32k -analyzeduration 0: tags and the header duration come from the header; identical output on 30 sampled
# tracks (2026-11-30), and far less read per file than the 5 MB default probe
tagread1(){ $BB nice -n 19 $FFM -nostdin -hide_banner -probesize 32768 -analyzeduration 0 -i "$1" -f ffmetadata - < /dev/null 2> $D/tag.err.$2 | $BB awk -F= -v p="$1" -v e="$D/tag.err.$2" '
  { k = tolower($1); v = substr($0, length($1) + 2); gsub(/[\t\r\\]/, " ", v)
    if (k == "title" && t == "") t = v; else if (k == "artist" && a == "") a = v; else if (k == "album" && al == "") al = v
    else if (k == "track" && tr == "") tr = v + 0; else if ((k == "date" || k == "year") && y == "") y = substr(v, 1, 4) }
  END { while ((getline l < e) > 0) if (match(l, /Duration: [0-9]+:[0-9]+:[0-9.]+/)) { split(substr(l, RSTART + 10, RLENGTH - 10), d, ":"); du = d[1] * 3600 + d[2] * 60 + d[3] }
    printf "%s\t%s\t%s\t%s\t%s\t%s\t%d\n", p, t, a, al, tr, y, du }'; }

# ---------------------------------------------------------------- escaping (JS / JSON strings, UTF-8 -> \uXXXX)
JSAWK='BEGIN { for (i = 1; i < 256; i++) ord[sprintf("%c", i)] = i }
function js(s,  o, i, n, b, b2, b3, cp) { o = ""; n = length(s)
  for (i = 1; i <= n; i++) { b = ord[substr(s, i, 1)]
    if (b < 32) continue; if (b == 34) { o = o "\\\""; continue } if (b == 92) { o = o "\\\\"; continue }
    if (b == 60) { o = o "\\u003c"; continue } if (b < 128) { o = o substr(s, i, 1); continue }
    b2 = ord[substr(s, i + 1, 1)]; b3 = ord[substr(s, i + 2, 1)]
    if (b >= 194 && b < 224 && b2 >= 128 && b2 < 192) { cp = (b - 192) * 64 + b2 - 128; i++ }
    else if (b >= 224 && b < 240 && b2 >= 128 && b2 < 192 && b3 >= 128 && b3 < 192) { cp = (b - 224) * 4096 + (b2 - 128) * 64 + b3 - 128; i += 2 }
    else if (b >= 240) { cp = 63; i += 3 } else cp = (b >= 160) ? b : 63
    o = o sprintf("\\u%04x", cp) }
  return "\"" o "\"" }'

# ---------------------------------------------------------------- queue + playback session
# queue file q: aid path title artist album dur   (dur 0 = unknown)
qline(){ $BB sed -n "$(($1 + 1))p" $D/q 2>/dev/null; }
qlen(){ $BB grep -c . $D/q 2>/dev/null || echo 0; }
rep(){ $BB cat $D/repeat 2>/dev/null || echo off; }
# next queue index after $1 for the feeder (repeat one = same track, all = wrap); empty = end
nextq(){ local n; n=$(qlen); case "$(rep)" in one) echo "$1"; return;; esac
  if [ $(($1 + 1)) -lt "$n" ]; then echo $(($1 + 1)); elif [ "$(rep)" = all ] && [ "$n" -gt 0 ]; then echo 0; fi; }
sess_on(){ [ -f $D/run.pid ] && kill -0 "$($BB cat $D/run.pid)" 2>/dev/null; }
mus_owner(){ sess_on && $BB pidof ub820play >/dev/null; }
ctlw(){ [ -p $CTL ] || return 1; ( echo "$1" > $CTL ) & _w=$!; _i=0
  while kill -0 $_w 2>/dev/null && [ $_i -lt 20 ]; do $BB usleep 100000; _i=$((_i + 1)); done
  kill -0 $_w 2>/dev/null && { kill $_w 2>/dev/null; return 1; }; return 0; }
# feed G IDX SS: one generation's feeder (run with stdout = the encoder's stdin)
feed(){ local G=$1 i=$2 ss=$3 t=0 fails=0 L P d HR=0 F R B C AF
  [ "$($BB cat $D/mode 2>/dev/null)" = jbh ] && HR=1
  : > $D/tl.$G
  while [ "$($BB cat $D/gen 2>/dev/null)" = "$G" ]; do
    L=$(qline "$i"); [ -n "$L" ] || break
    P=$(printf '%s' "$L" | $BB cut -f2)
    printf '%s\t%s\t%s\n' "$i" "$t" "${ss:-0}" >> $D/tl.$G
    $BB rm -f $D/prog.$G
    if [ -r "$P" ] && [ $HR = 1 ]; then   # hi-res: the track's own format, a header first (ub820play --framed)
      F=$(hr_fmt "$P"); set -- $F; R=${2:-48000}; B=${3:-16}; C=${4:-2}; AF=""
      # diagnostic: /tmp/ub820music.hires32 sends 24-bit sources as s32le (quant 32, low byte 0: still bit-exact)
      [ "$B" = 24 ] && [ -f /tmp/ub820music.hires32 ] && B=32
      [ "$5" = lossy ] && AF="aresample=$R:osf=s16:dither_method=triangular:filter_size=64:phase_shift=10"
      [ -z "$AF" ] && [ "$1" != "$R" ] && AF="aresample=$R:filter_size=64:phase_shift=10"
      log "feed $G: queue $i ${P##*/}: ${1:-?} Hz -> $R Hz $B bit ${C}ch${AF:+ (converted)}"
      printf '%-63s\n' "#UB820-PCM-FMT1 $R $B $C"
      $FFM -nostdin -v error ${ss:+-ss $ss} -i "$P" -map 0:a:0 ${AF:+-af "$AF"} $([ "$6" = 1 ] || echo "-ac $C") \
        -c:a pcm_s${B}le -f s${B}le -progress $D/prog.$G - 2>> $D/dec.log < /dev/null
    elif [ -r "$P" ]; then
      $FFM -nostdin -v error ${ss:+-ss $ss} -i "$P" -map 0:a:0 -af "aresample=48000:osf=s16:dither_method=triangular" -ac 2 \
        -f s16le -progress $D/prog.$G - 2>> $D/dec.log < /dev/null
    fi
    d=$($BB sed -n 's/^out_time_us=\([0-9]*\).*/\1/p' $D/prog.$G 2>/dev/null | $BB tail -n 1)
    d=$($BB awk -v u="${d:-0}" 'BEGIN { printf "%.6f", u / 1000000 }')
    if $BB awk -v d="$d" 'BEGIN { exit !(d < 0.3) }'; then fails=$((fails + 1)); log "feed $G: no audio from queue entry $i (${P##*/})"
      [ $fails -ge 3 ] && break
    else fails=0; fi
    t=$($BB awk -v a="$t" -v b="$d" 'BEGIN { printf "%.6f", a + b }'); ss=""
    i=$(nextq "$i"); [ -n "$i" ] || break
  done
  printf 'end\t%s\n' "$t" >> $D/tl.$G; }
lpcm_on(){ [ -f /tmp/ub820music.lpcm ] || [ -f /conf/ub820music.lpcm ]; }
# hi-res (opt-in, implies the jukebox): /tmp or /conf ub820music.hires (0 bytes)
hr_on(){ [ -f /tmp/ub820music.hires ] || [ -f /conf/ub820music.hires ]; }
# hr_fmt FILE -> "SRC_HZ HZ BITS CH lossy|lossless SAMECH": the jukebox format for this track (stock WAV jukebox limits,
# libmpc mpc_fmd_SetAudioInf_wav: 44.1/48/88.2/96/176.4/192 kHz, 16/24/32 bit, mono/stereo). Lossless sources keep
# rate and depth (no filter: bit-exact); >192 kHz halves to 176.4/192; odd rates go to 48 (or 44.1 for the 11.025
# family); lossy codecs go to 16 bit with dither at their own rate (so MP3 and CD FLAC share a format: gapless);
# more than 2 channels are downmixed to stereo (multichannel through the jukebox is unproven).
hr_fmt(){ $FFM -hide_banner -nostdin -i "$1" 2>&1 < /dev/null | $BB awk '/Stream #.*Audio:/ {
    s = $0; sub(/.*Audio: /, "", s); n = split(s, f, ", "); co = f[1]; sub(/ .*/, "", co); r = 0; ch = 0; sf = ""
    for (i = 2; i <= n; i++) { if (f[i] ~ /^[0-9]+ Hz$/) r = f[i] + 0
      else if (f[i] == "mono" || f[i] == "1 channels") ch = 1; else if (f[i] == "stereo" || f[i] == "2 channels") ch = 2
      else if (f[i] ~ /^[0-9]+ channels$/ || f[i] ~ /^[0-9.]+(\(.*\))?$/ || f[i] ~ /^(quad|hexagonal|octagonal|downmix)/) ch = 9
      else if (f[i] ~ /^(u8|s16|s32|s64|flt|dbl)p?( |$)/) sf = f[i] }
    lossy = (co ~ /^(mp3|mp2|mp1|aac|vorbis|opus|wmav|ac3|eac3|dts|cook|ra_|atrac|qdm|amr|gsm|adpcm)/)
    if (r == 44100 || r == 48000 || r == 88200 || r == 96000 || r == 176400 || r == 192000) t = r
    else if (r > 192000) t = (r % 44100 == 0) ? 176400 : 192000; else if (r > 0 && r % 11025 == 0) t = 44100; else t = 48000
    if (lossy) b = 16; else if (sf ~ /\((2[0-4]|1[7-9]) bit\)/) b = 24; else if (sf ~ /^(u8|s16)/) b = 16
    else if (sf ~ /^s32/ && sf !~ /bit\)/) b = 32; else b = 24
    c = (ch == 1) ? 1 : 2
    printf "%d %d %d %d %s %d\n", r, t, b, c, lossy ? "lossy" : "lossless", (ch == c) ? 1 : 0; exit }'; }
# jukebox (opt-in, 2026-11-30, findings/jukebox.md): audio only, no video. ub820play --jukebox plays the feeder's PCM
# through libavd's jukebox (as the stock USB player plays WAV). Flag: /tmp or /conf ub820music.jukebox (0 bytes).
# If it cannot start, or the decoder never takes the audio, the session falls back to the black-video path.
jb_on(){ [ -f /tmp/ub820music.jukebox ] || [ -f /conf/ub820music.jukebox ] || hr_on; }
# gen_start G IDX SS: start generation G (feeder | encoder > FIFO in.G; jukebox: feeder > FIFO in.G), detached
gen_start(){ local G=$1
  echo "$G" > $D/gen; $BB rm -f $D/in.$G; $BB mkfifo $D/in.$G || return 1
  if [ "$($BB cat $D/mode 2>/dev/null)" = jb ] || [ "$($BB cat $D/mode 2>/dev/null)" = jbh ]; then
    $BB setsid $BB sh -c "\"$SELF\" feed $G $2 \"$3\" > $D/in.$G" < /dev/null > /dev/null 2>&1 7>&- &
    echo $! > $D/gpid.$G; return 0; fi
  # the codec is fixed per session (ub820play's --acodec and the bound vcavsrv are set at the session start): follow
  # the session's marker, not the live flag. 2026-12-01: LPCM toggled off mid-session -> the next track came as AC-3
  # into the LPCM decoder -> silence (ABB underflow every 2 s). A changed setting applies from the next session.
  if [ -f /tmp/ub820music.lpcm.act ]; then AO="-c:a pcm_bluray"; else AO="-c:a ac3 -b:a 640k"; fi
  $BB setsid $BB sh -c "\"$SELF\" feed $G $2 \"$3\" | $FFM -nostdin -v error -f s16le -ar 48000 -ac 2 -i - -stream_loop -1 -i $BLACK \
    -map 1:v -map 0:a -c:v copy $AO -shortest -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -streamid 1:4352 \
    -pcr_period 20 - > $D/in.$G 2>> $D/enc.log" < /dev/null > /dev/null 2>&1 7>&- &
  echo $! > $D/gpid.$G; }
gen_kill(){ local p; for f in $D/gpid.*; do [ -f "$f" ] || continue; g=${f##*.}; [ "$g" = "$1" ] && continue
    p=$($BB cat "$f"); [ -n "$p" ] && kill -- -"$p" 2>/dev/null; kill "$p" 2>/dev/null; $BB rm -f "$f" $D/in.$g $D/prog.$g; done
  for f in $D/tl.*; do g=${f##*.}; [ "$g" = "$1" ] || [ "$g" = "$2" ] || $BB rm -f "$f"; done; }
# stop a film session (ub820run.sh) the way media.cgi does, before music takes the decoder
film_stop(){ film_on || return 0; log "stopping the film for music"
  [ -f /tmp/ub820run.prompt ] && echo stop > /tmp/ub820run.answer; ctlw stop
  for n in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do film_on || return 0; $BB sleep 1; done
  for p in $($BB pgrep -f ub820run.sh); do kill "$p" 2>/dev/null; done; $BB sleep 2; }
# the session runner (detached): one ub820play for the whole music session
run(){ echo $$ > $D/run.pid; trap 'run_end' EXIT; trap 'exit 143' TERM INT HUP
  echo starting > $D/state; film_stop
  i=0; while $BB pidof ub820play >/dev/null && [ $i -lt 20 ]; do ctlw stop; $BB sleep 1; i=$((i + 1)); done
  [ -e /tmp/vcavsrv.alive ] && ! $BB pidof vcavsrv >/dev/null && $BB rm -f /tmp/vcavsrv.alive
  VREAL=$($BB readlink -f /usr/local/bin/vcavsrv); [ -n "$VREAL" ] || VREAL=/usr/local/bin/vcavsrv
  while $BB grep -q " $VREAL " /proc/mounts; do $BB umount -l "$VREAL" 2>/dev/null || break; done
  fip_loop & FPID=$!
  if jb_on; then   # jukebox: audio only; rc 3/20-23 = it did not play -> the black-video path below
    M=jb; JX=""
    # debug knobs for a CGI/TV-started session: UB820_JB_* lines (e.g. UB820_JB_OUTOPT=1, UB820_JB_RTYPES=0x1d,
    # UB820_JB_RESTORE16=0, UB820_JB_FS_SETTLE_MS=500) in /tmp/ub820music.env are exported to ub820play
    [ -r /tmp/ub820music.env ] && { set -a; . /tmp/ub820music.env; set +a; log "session: env from /tmp/ub820music.env"; }
    # hi-res needs the s24le/s32le muxers (ffmpeg-music built 2026-12-01 or later); else 48 kHz s16
    if hr_on; then if $FFM -hide_banner -muxers 2>/dev/null | $BB grep -q ' s24le '; then M=jbh; JX=--framed
      else log "session: hi-res asked, but $FFM has no s24le muxer: 48 kHz jukebox"; fi; fi
    echo $M > $D/mode; $BB rm -f /tmp/ub820music.lpcm.act $D/in.* $D/tl.* $D/gpid.* $D/prog.* $D/play.jb.log $PST; : > $D/dec.log
    gen_start 1 "$1" "$2"; echo 1 > $D/gen.play
    log "session: start at queue $1 ${2:+(at $2 s)}, audio $([ $M = jbh ] && echo 'PCM at each track'"'"'s own rate/depth (jukebox hi-res' || echo 'PCM 48 kHz (jukebox'), no video)"
    echo playing > $D/state
    $PL --jukebox $JX --ctl $CTL --status $PST $D/in.1 > $D/play.log 2>&1
    RC=$?; log "session: jukebox player exit $RC"
    case $RC in 3|20|21|22|23) ;; *) return;; esac
    # resume where the jukebox stopped (a failure can also come mid-session: no drain / a write error)
    S=$(status); q=$(sget qi); p=$(sget pos); p=${p%.*}; [ -n "$q" ] && [ "$q" -ge 0 ] 2>/dev/null && set -- "$q" "${p:-0}"
    log "session: the jukebox did not play (rc $RC, see play.jb.log): black-video path from queue $1 at ${2:-0} s"
    $BB mv -f $D/play.log $D/play.jb.log; gen_kill none; $BB rm -f $D/gen.play
  fi
  echo av > $D/mode
  # LPCM: the music session runs on the DIVX route, where mocserver reads the attribute table of type 0x16; untyped
  # vcavsrv reports under 0x19, so HDMI followed a stale Dolby entry (C:ddg = bitstream) and the decoded LPCM was
  # silent (findings/flac-lossless.md). Bind a copy with the two AUDIO report sites typed 0x16 (as ub820run.sh does).
  AC=1; if lpcm_on && [ -x $BIN/vcavsrv.ll_all ]; then VB=$BIN/vcavsrv.ll_all
    $BB rm -f $D/lpcm.typed
    if [ "${UBM_LPCM_TYPED:-1}" = 1 ] && mus_typed $VB; then VB=/tmp/vcavsrv.mus; : > $D/lpcm.typed; log "session: LPCM with vcavsrv.ll_all typed 0x16"; fi
    $BB mount --bind $VB /usr/local/bin/vcavsrv && AC=0x2b
  else $BB rm -f /tmp/ub820music.lpcm.act
    # AC-3 (2026-12-03): with the HD route back on, each HD film leaves its own audio type in the 0x16 table (an AAC
    # film: PCM), and the AC-3 session inherited it (soundbar "PCM", the DSP decoding the AC-3). A typed copy of the
    # stock vcavsrv reports the stream's own type (AC-3 = Dolby) under 0x16, so the soundbar gets Dolby bitstream.
    VS=$($BB readlink -f /usr/local/bin/vcavsrv); [ -n "$VS" ] || VS=/usr/local/bin/vcavsrv
    if [ "${UBM_AC3_TYPED:-1}" = 1 ] && mus_typed "$VS" && $BB mount --bind /tmp/vcavsrv.mus /usr/local/bin/vcavsrv; then
      log "session: AC-3 with the stock vcavsrv typed 0x16"; fi
  fi
  [ "$AC" = 0x2b ] && : > /tmp/ub820music.lpcm.act || $BB rm -f /tmp/ub820music.lpcm.act
  $BB rm -f $D/in.* $D/tl.* $D/gpid.* $D/prog.*; : > $D/dec.log; : > $D/enc.log
  gen_start 1 "$1" "$2"; echo 1 > $D/gen.play
  log "session: start at queue $1 ${2:+(at $2 s)}, audio $([ "$AC" = 1 ] && echo AC-3 || echo LPCM)"
  echo playing > $D/state
  UB820_PREREAD=0 UB820_REOPEN_PREREAD=0 UB820_SLOWSECS=99999 UB820_CURFILE= UB820_OSDMSG= \
    $PL --hd --apid 0x1100 --acodec $AC --block 1048576 --ctl $CTL --status $PST $D/in.1 > $D/play.log 2>&1
  RC=$?; log "session: player exit $RC"; }
# typed copy of a vcavsrv build for the DIVX route: AUDIO report sites 0x5938 / 0x6626 (movne #0x19 -> #0x16),
# each byte checked before and after (hd-route.md 1.2; ub820run.sh hd_typed does all films this way) -> /tmp/vcavsrv.mus
mus_typed(){ [ -r "$1" ] || return 1; $BB cp "$1" /tmp/vcavsrv.mus.new 2>/dev/null || return 1
  for _o in 0x5938 0x6626; do
    [ "$($BB dd if=/tmp/vcavsrv.mus.new bs=1 skip=$((_o)) count=1 2>/dev/null | $BB hexdump -v -e '1/1 "%02x"')" = 19 ] || { $BB rm -f /tmp/vcavsrv.mus.new; return 1; }
    printf '\026' | $BB dd of=/tmp/vcavsrv.mus.new bs=1 seek=$((_o)) conv=notrunc 2>/dev/null
    [ "$($BB dd if=/tmp/vcavsrv.mus.new bs=1 skip=$((_o)) count=1 2>/dev/null | $BB hexdump -v -e '1/1 "%02x"')" = 16 ] || { $BB rm -f /tmp/vcavsrv.mus.new; return 1; }; done
  $BB chmod 755 /tmp/vcavsrv.mus.new && $BB mv -f /tmp/vcavsrv.mus.new /tmp/vcavsrv.mus; }
run_end(){ echo 0 > $D/gen; [ -n "${FPID:-}" ] && kill "$FPID" 2>/dev/null; gen_kill none
  # after a typed LPCM session: the DIVX table back to Dolby, so the next AC-3 session bitstreams as before
  # (a chosen value, not a read-back of the earlier state: mocserver cannot report stored attributes)
  [ -f $D/lpcm.typed ] && [ -x $BIN/mocreport ] && $BIN/mocreport 0 0x16 0x23=0 0x2c=2 0x2d=2 0x27=0 > /dev/null 2>&1; $BB rm -f $D/lpcm.typed
  $BB pkill -f "ub820music.sh feed" 2>/dev/null; $BB rm -f $D/in.* $D/run.pid $D/gen.play
  [ -x $BIN/fipset ] && $BIN/fipset restore > /dev/null 2>&1
  VREAL=$($BB readlink -f /usr/local/bin/vcavsrv); $BB grep -q " ${VREAL:-/usr/local/bin/vcavsrv} " /proc/mounts && $BB umount -l "${VREAL:-/usr/local/bin/vcavsrv}" 2>/dev/null
  echo stopped > $D/state; }
# front panel: "> TITLE - ARTIST" scrolling (10 characters), PAUSE while paused
fip_loop(){ [ -x $BIN/fipset ] && [ "${UB820_FIP:-1}" != 0 ] || return 0; o=0; last=""
  while :; do $BB sleep 1; S=$(status); q=$(printf '%s\n' "$S" | $BB sed -n 's/^qi=//p')
    if printf '%s\n' "$S" | $BB grep -q '^st=paused'; then x="  PAUSE   "
    else t=$(printf '%s\n' "$S" | $BB sed -n 's/^title=//p' | $BB tr 'a-z' 'A-Z' | $BB tr -cd ' -~' | $BB cut -c1-60)
      [ "$q" != "$last" ] && { o=0; last=$q; }
      if [ ${#t} -le 10 ]; then x=$t; else s="$t   $t"; x=$(printf '%s' "$s" | $BB cut -c$((o + 1))-$((o + 10))); o=$(( (o + 2) % (${#t} + 3) )); fi; fi
    [ -n "$x" ] && $BIN/fipset text "$x" > /dev/null 2>&1; done; }
# newgen IDX SS: jump inside the running session (reopen), else start a session
newgen(){ if ! mus_owner; then start_session "$1" "$2"; return; fi
  G=$(( $($BB cat $D/gen 2>/dev/null || echo 1) + 1 )); OG=$($BB cat $D/gen.play 2>/dev/null)
  gen_start $G "$1" "$2"; T0=$($BB date +%s)
  if ! ctlw "reopen $D/in.$G $G"; then log "reopen $G: ctl write failed"; restart_session "$1" "$2"; return; fi
  i=0; R=""; while [ $i -lt 150 ]; do R=$($BB sed -n "s/.* seek=$G:\([a-z]*\).*/\1/p" $PST 2>/dev/null)
    case "$R" in ok|failed|refused) break;; esac; $BB usleep 100000; i=$((i + 1)); done
  log "reopen $G (queue $1 ${2:+at $2 s}): ${R:-timeout} after $((i / 10)).$((i % 10)) s"
  case "$R" in ok) echo $G > $D/gen.play; gen_kill $G "$OG";; refused|"") restart_session "$1" "$2";; esac; }
start_session(){ $BB setsid $BB sh "$SELF" run "$1" "$2" < /dev/null >> $D/music.log 2>&1 7>&- &
  i=0; while [ $i -lt 50 ] && ! sess_on; do $BB usleep 100000; i=$((i + 1)); done; }
restart_session(){ stop_session; start_session "$1" "$2"; }
stop_session(){ sess_on || return 0; ctlw stop
  i=0; while [ $i -lt 100 ] && sess_on; do $BB usleep 100000; i=$((i + 1)); done
  sess_on && kill "$($BB cat $D/run.pid)" 2>/dev/null; $BB sleep 1; }
# durations for the queue (background): fill dur=0 entries from tags.tsv, then by a header probe
qdur(){ [ -s $D/q ] || return 0
  $BB awk -F "$TAB" -v T=$D/tags.tsv 'FILENAME == T { if ($7 > 0) d[$1] = $7; next } { if ($6 + 0 == 0 && ($2 in d)) $6 = d[$2]; print }' OFS="$TAB" $D/tags.tsv $D/q > $D/q.k \
    && $BB mv -f $D/q.k $D/q
  ( n=0; while IFS="$TAB" read -r a p t ar al du; do n=$((n + 1)); [ $n -le 60 ] || break; [ "${du:-0}" = 0 ] || continue
      x=$(tagread "$p" q exact); printf '%s\n' "$x" >> $D/tags.tsv; done < $D/q
    $BB awk -F "$TAB" -v T=$D/tags.tsv 'FILENAME == T { if ($7 > 0) d[$1] = $7; next } { if ($6 + 0 == 0 && ($2 in d)) $6 = d[$2]; print }' OFS="$TAB" $D/tags.tsv $D/q > $D/q.k2 \
      && $BB mv -f $D/q.k2 $D/q ) < /dev/null > /dev/null 2>&1 7>&- & }
# setq: build the queue from tracks.tsv lines on stdin (aid title path), tags preferred for titles
setq(){ [ -f $D/tags.tsv ] || : > $D/tags.tsv
  $BB awk -F "$TAB" -v A=$D/albums.tsv -v T=$D/tags.tsv 'BEGIN { while ((getline l < A) > 0) { split(l, f, "\t"); an[f[1]] = f[3]; ar[f[1]] = f[2] } }
    FILENAME == T { tt[$1] = $2; ta[$1] = $3; du[$1] = $7; next }
    { p = $3; t = (p in tt && tt[p] != "") ? tt[p] : $2; a = (p in ta && ta[p] != "") ? ta[p] : ar[$1]
      printf "%s\t%s\t%s\t%s\t%s\t%d\n", $1, p, t, a, an[$1], du[p] }' $D/tags.tsv - > $D/q.new
  [ -s $D/q.new ] || return 1; $BB mv -f $D/q.new $D/q; $BB rm -f $D/q.orig; }
shuf_q(){ # $1 = queue index to keep first (current track), -1 = none
  $BB awk -v k="$1" 'BEGIN { srand() } { if (NR - 1 == k) print "0\t" $0; else print (1 + rand()) "\t" $0 }' $D/q | $BB sort -n -k1,1 | $BB cut -f2- > $D/q.s; }
play_album(){ AID=$(printf '%s' "$1" | $BB tr -cd 0-9); K=${2:-0}; [ -n "$AID" ] || return 1
  $BB awk -F "$TAB" -v a="$AID" '$1 == a' $D/tracks.tsv | setq || return 1
  play_q "$K" "$3"; }
play_q(){ K=${1:-0}
  if [ "$2" = 1 ]; then $BB cp $D/q $D/q.orig; shuf_q -1; $BB mv -f $D/q.s $D/q; K=0; echo 1 > $D/shuffle; else $BB rm -f $D/shuffle; fi
  qdur; newgen "$K" ""; }
# status: the now-playing state as key=value lines
status(){ $BB awk -F "$TAB" -v D=$D -v PST=$PST -v ST="$($BB cat $D/state 2>/dev/null)" -v ON="$(sess_on && echo 1)" -v R="$(rep)" -v SH="$([ -f $D/shuffle ] && echo 1 || echo 0)" '
  BEGIN { while ((getline l < PST) > 0) s = l; n = split(s, kv, " "); for (i = 1; i <= n; i++) { e = index(kv[i], "="); v[substr(kv[i], 1, e - 1)] = substr(kv[i], e + 1) }
    g = 1; if ("seek" in v) { split(v["seek"], q, ":"); if (q[2] == "ok") g = q[1] } pos = v["pos"] + 0
    st = ON ? ST : "stopped"; if (ON && v["state"] ~ /paused/) st = "paused"; if (ON && st == "playing" && v["state"] == "prebuffer") st = "starting"
    tl = D "/tl." g; qi = -1; while ((getline l < tl) > 0) { split(l, f, "\t"); if (f[1] == "end") { endt = f[2]; continue } if (f[2] + 0 <= pos + 0.05 || qi < 0) { qi = f[1]; t0 = f[2]; ss = f[3]; nx = -1 } else if (nx < 0) { nx = f[1]; t1 = f[2] } }
    if (qi < 0 && ON) { qi = 0 } }
  { L[NR - 1] = $0 } END {
    if (qi >= 0 && (qi in L)) { split(L[qi], c, "\t"); tp = pos - t0 + ss; if (tp < 0) tp = 0; du = c[6] + 0
      if (nx >= 0 && du == 0) du = t1 - t0 + ss; if (nx < 0 && endt != "" && du == 0) du = endt - t0 + ss
      print "st=" st; print "qi=" qi; print "aid=" c[1]; print "title=" c[3]; print "artist=" c[4]; print "album=" c[5]
      printf "pos=%.1f\ndur=%.1f\n", tp, du }
    else print "st=" (ON ? st : "stopped")
    nq = (qi >= 0) ? qi + 1 : 0; if (R == "one") nq = qi; else if (nq >= NR && R == "all") nq = 0
    if (qi >= 0 && nq < NR && (nq in L)) { split(L[nq], c, "\t"); print "next=" c[3] " - " c[4]; print "nqi=" nq }
    print "qn=" NR; print "repeat=" R; print "shuffle=" SH }' $D/q 2>/dev/null || echo "st=stopped"; }
sget(){ printf '%s\n' "$S" | $BB sed -n "s/^$1=//p" | $BB head -n 1; }
ctl_cmd(){ S=$(status); qi=$(sget qi); pos=$(sget pos); qi=${qi:-0}
  case "$1" in
    next) n=$(( qi + 1 )); [ $n -ge "$(qlen)" ] && { [ "$(rep)" = all ] && n=0 || { stop_session; return; }; }; newgen $n "";;
    prev) if $BB awk -v p="${pos:-0}" 'BEGIN { exit !(p > 4) }'; then newgen $qi ""; else n=$(( qi - 1 )); [ $n -lt 0 ] && n=0; newgen $n ""; fi;;
    jump) n=$(printf '%s' "$2" | $BB tr -cd 0-9); [ -n "$n" ] && [ "$n" -lt "$(qlen)" ] && newgen "$n" "";;
    seek) s=$(printf '%s' "$2" | $BB tr -cd 0-9); [ -n "$s" ] && newgen $qi "$s";;
    seekrel) s=$($BB awk -v p="${pos:-0}" -v d="$2" -v u="$(sget dur)" 'BEGIN { x = p + d; if (u > 0 && x > u - 2) x = u - 2; if (x < 0) x = 0; printf "%d", x }'); newgen $qi "$s";;
    pause) ctlw pause;; resume) ctlw resume;;
    toggle) [ "$(sget st)" = paused ] && ctlw resume || ctlw pause;;
    stop) stop_session;;
    # repeat: the feeder runs minutes ahead (ub820play reads ahead), so a change re-feeds from the current position
    repeat) case "$2" in off|all|one) echo "$2" > $D/repeat;; cycle) case "$(rep)" in off) echo all;; all) echo one;; *) echo off;; esac > $D/repeat.k && $BB mv -f $D/repeat.k $D/repeat;; esac
      mus_owner && newgen $qi "${pos%.*}";;
    shuffle) v=$2; [ "$v" = toggle ] && { [ -f $D/shuffle ] && v=0 || v=1; }
      if [ "$v" = 1 ] && [ ! -f $D/shuffle ]; then $BB cp $D/q $D/q.orig; shuf_q "$qi"; $BB mv -f $D/q.s $D/q; echo 1 > $D/shuffle
        mus_owner && newgen 0 "${pos%.*}"
      elif [ "$v" = 0 ] && [ -f $D/shuffle ]; then cur=$(qline "$qi" | $BB cut -f2); $BB rm -f $D/shuffle
        [ -s $D/q.orig ] && $BB mv -f $D/q.orig $D/q
        n=$($BB awk -F "$TAB" -v p="$cur" '$2 == p { print NR - 1; exit }' $D/q); mus_owner && newgen "${n:-0}" "${pos%.*}"; fi;;
  esac; }

# ---------------------------------------------------------------- on-TV admin view (JS module text)
# admMu = now playing / library state; admMuL = list rows; admMuT = list total; admMuH = header
tv(){ cmd=$1; a1=$(printf '%s' "$2" | $BB tr -cd 0-9); a2=$(printf '%s' "$3" | $BB tr -cd 0-9); a1=${a1:-0}; a2=${a2:-0}
  ix_ensure
  # npw: after a play / skip, wait for the detached control job (it holds ctl.lock) and for the start, max ~8 s
  if [ "$cmd" = npw ]; then $BB usleep 300000; $BB timeout 8 $BB flock $D/ctl.lock true 2>/dev/null
    i=0; while [ $i -lt 40 ] && status | $BB grep -q '^st=starting'; do $BB usleep 200000; i=$((i + 1)); done; cmd=np; fi
  S=$(status); set -- $($BB cat $D/ix.stat 2>/dev/null)
  # ix = scan state key, ixt = its text, v = library version (time of the last album list), film = a film plays (no redraws)
  { printf '%s\n' "$S" | $BB awk -F= -v ixl="$($BB head -n 1 $D/ix.state 2>/dev/null)" -v na="${1:-0}" -v nt="${2:-0}" -v v="${4:-0}" -v fm="$(film_on && echo 1 || echo 0)" "$JSAWK"' { k[$1] = substr($0, length($1) + 2) }
      END { printf "admMu={"; c = ""; for (x in k) { printf "%s%s:%s", c, x, js(k[x]); c = "," } t = index(ixl, "\t"); ik = t ? substr(ixl, 1, t - 1) : ixl; it = t ? substr(ixl, t + 1) : ixl
        printf "%six:%s,ixt:%s,na:%d,nt:%d,v:%d,film:%d};\n", c, js(ik), js(it), na, nt, v, fm }'
    case "$cmd" in
      albums) $BB awk -F "$TAB" -v o=$a1 -v n=${a2:-10} -v TL="$(thl)" "$JSAWK"' BEGIN { q9 = split(TL, x9, " "); for (i = 1; i <= q9; i++) TH[x9[i]] = 1 }'' { if (NR > o && NR <= o + n) r[NR] = sprintf("[\"%s\",%s,%s,%d]", $1, js($3), js($2), (($1 ".jpg") in TH)) }
          END { printf "admMuT=%d;admMuL=[", NR; c = ""; for (i = o + 1; i <= o + n && i <= NR; i++) { printf "%s%s", c, r[i]; c = "," } print "];" }' $D/albums.tsv;;
      artists) $BB awk -F "$TAB" -v o=$a1 -v n=${a2:-10} "$JSAWK"' { if (NR > o && NR <= o + n) r[NR] = sprintf("[%s,%d]", js($1), $2) }
          END { printf "admMuT=%d;admMuL=[", NR; c = ""; for (i = o + 1; i <= o + n && i <= NR; i++) { printf "%s%s", c, r[i]; c = "," } print "];" }' $D/artists.tsv;;
      artist) ar=$($BB sed -n "$((a1 + 1))p" $D/artists.tsv | $BB cut -f1)
        $BB awk -F "$TAB" -v ar="$ar" -v TL="$(thl)" "$JSAWK"' BEGIN { q9 = split(TL, x9, " "); for (i = 1; i <= q9; i++) TH[x9[i]] = 1 }'' $2 == ar { r[++n] = sprintf("[\"%s\",%s,%s,%d]", $1, js($3), js($2), (($1 ".jpg") in TH)) }
          END { printf "admMuH=%s;admMuT=%d;admMuL=[", js(ar), n; for (i = 1; i <= n; i++) printf "%s%s", (i > 1 ? "," : ""), r[i]; print "];" }' $D/albums.tsv;;
      album) $BB awk -F "$TAB" -v a=$a1 -v TL="$(thl)" "$JSAWK"' BEGIN { q9 = split(TL, x9, " "); for (i = 1; i <= q9; i++) TH[x9[i]] = 1 }'' FILENAME ~ /albums/ { if ($1 == a) { h = sprintf("[\"%s\",%s,%s,%s,%d]", $1, js($3), js($2), js($4), (($1 ".jpg") in TH)) } next }
          FILENAME ~ /tags/ { tt[$1] = $2; du[$1] = $7; next }
          $1 == a { n++; t = ($3 in tt && tt[$3] != "") ? tt[$3] : $2; r[n] = sprintf("[%s,%d]", js(t), du[$3]) }
          END { printf "admMuH=%s;admMuT=%d;admMuL=[", (h == "" ? "null" : h), n; for (i = 1; i <= n; i++) printf "%s%s", (i > 1 ? "," : ""), r[i]; print "];" }' $D/albums.tsv $D/tags.tsv $D/tracks.tsv;;
      queue) $BB awk -F "$TAB" -v o=$a1 -v n=${a2:-10} "$JSAWK"' { if (NR > o && NR <= o + n) r[NR] = sprintf("[%s,%s,%d]", js($3), js($4), $6) }
          END { printf "admMuT=%d;admMuL=[", NR; c = ""; for (i = o + 1; i <= o + n && i <= NR; i++) { printf "%s%s", c, r[i]; c = "," } print "];" }' $D/q 2>/dev/null || echo 'admMuT=0;admMuL=[];';;
      # 2026-11-30: no artwork fetch while an album loads or plays (it read the album files over the network next to
      # the music stream). Album art comes only from Rescan; now playing shows that Rescan thumbnail, if there is one.
      np) a=$(sget aid); [ -n "$a" ] && [ ! -f $W/b/$a.jpg ] && [ -f $W/t/$a.jpg ] && { $BB mkdir -p $W/b; $BB ln -sf ../t/$a.jpg $W/b/$a.jpg; }
          printf 'admMuB=%d;\n' "$([ -n "$a" ] && [ -f $W/b/$a.jpg ] && echo 1 || echo 0)";;
    esac; }; }
thl(){ $BB ls $W/t 2>/dev/null | $BB grep '\.jpg$' | $BB tr '\n' ' '; }
# index_bg [-f]: start a scan (-f = Rescan: restart a running one); the state says so at once
index_bg(){ ix_state start "Starting the music library scan..."; $BB setsid $BB nice -n 19 $BB sh "$SELF" index "$@" < /dev/null > /dev/null 2>&1 7>&- & }
# tvctl CMD ARGS: actions from the TV (the admin CGI checked POST + token; only digits / fixed words reach here)
tvctl_do(){ a1=$(printf '%s' "$2" | $BB tr -cd 0-9); a2=$(printf '%s' "$3" | $BB tr -cd 0-9)
  case "$1" in
    play) play_album "$a1" "${a2:-0}" "";; shufalbum) play_album "$a1" 0 1;;
    playall) $BB cat $D/tracks.tsv | setq && play_q 0 1;;
    playartist) ar=$($BB sed -n "$((a1 + 1))p" $D/artists.tsv | $BB cut -f1)
      $BB awk -F "$TAB" -v ar="$ar" -v A=$D/albums.tsv 'FILENAME == A { if ($2 == ar) k[$1] = 1; next } ($1 in k)' $D/albums.tsv $D/tracks.tsv | setq && play_q 0 "${a2:-0}";;
    next|prev|pause|resume|toggle|stop) ctl_cmd "$1";;
    jump) ctl_cmd jump "$a1";; seek) ctl_cmd seek "$a1";; seekfwd) ctl_cmd seekrel 30;; seekback) ctl_cmd seekrel -10;;
    shuffle) ctl_cmd shuffle toggle;; repeat) ctl_cmd repeat cycle;;
    rescan) index_bg -f;;
  esac; }
# tvctl: quick ones (pause/resume) at once; the rest detached and one at a time (flock), so the TV / web page
# never waits for a reopen (~1-2 s) and two quick key presses cannot race
tvctl(){ case "$1" in pause|resume|toggle|rescan) tvctl_do "$@";;
    *) $BB setsid $BB sh "$SELF" locked "$@" < /dev/null >> $D/music.log 2>&1 &;; esac; }
locked(){ exec 7> $D/ctl.lock; $BB flock 7; tvctl_do "$@"; }

# ---------------------------------------------------------------- web remote (?mu=...)
qv(){ printf '&%s' "$QUERY_STRING" | $BB sed -n "s/.*&$1=\([0-9a-z+-]*\).*/\1/p" | $BB head -c 12; }
json_hdr(){ printf 'Content-Type: application/json\r\nCache-Control: no-store\r\n\r\n'; }
cgi(){ m=$(qv mu); a=$(qv a | $BB tr -cd 0-9); k=$(qv k | $BB tr -cd 0-9); v=$(qv v)
  case "$m" in
    # ix = scan state key, ixt = its text, ixn = "albums tracks secs version ..." (version changes = refetch lib), film = 1 while a film plays
    st) json_hdr; ix_ensure; S=$(status); printf '%s\n' "$S" | $BB awk -F= -v ixl="$($BB head -n 1 $D/ix.state 2>/dev/null)" -v ixn="$($BB cat $D/ix.stat 2>/dev/null)" -v lp="$(lpcm_on && echo 1 || echo 0)" -v fm="$(film_on && echo 1 || echo 0)" "$JSAWK"' { k[$1] = substr($0, length($1) + 2) }
        END { printf "{"; c = ""; for (x in k) { printf "%s\"%s\":%s", c, x, js(k[x]); c = "," } t = index(ixl, "\t"); ik = t ? substr(ixl, 1, t - 1) : ixl; it = t ? substr(ixl, t + 1) : ixl
          printf "%s\"ix\":%s,\"ixt\":%s,\"ixn\":%s,\"lpcm\":%s,\"film\":%d,\"q\":[", c, js(ik), js(it), js(ixn), lp, fm }'
      $BB awk -F "$TAB" -v qi="$(sget qi)" "$JSAWK"' { if (NR - 1 >= qi - 2 && NR - 1 <= qi + 25) { printf "%s[%d,%s,%s,%s,%d]", c, NR - 1, js($3), js($4), js($1), $6; c = "," } }' $D/q 2>/dev/null
      printf ']}\n'; exit 0;;
    lib) json_hdr; ix_ensure
      $BB awk -F "$TAB" -v TL="$(thl)" "$JSAWK"' BEGIN { q9 = split(TL, x9, " "); for (i = 1; i <= q9; i++) TH[x9[i]] = 1 }'' { printf "%s[\"%s\",%s,%s,%s,%d,%d]", (NR > 1 ? "," : "["), $1, js($3), js($2), js($4), $5, (($1 ".jpg") in TH) } END { if (!NR) printf "["; print "]" }' $D/albums.tsv 2>/dev/null || echo '[]'; exit 0;;
    al) json_hdr; $BB awk -F "$TAB" -v a="$a" "$JSAWK"' FILENAME ~ /tags/ { tt[$1] = $2; ta[$1] = $3; du[$1] = $7; tn[$1] = $5; next }
        $1 == a { t = ($3 in tt && tt[$3] != "") ? tt[$3] : $2; printf "%s[%s,%s,%d,%s]", (n++ ? "," : "["), js(t), js(ta[$3]), du[$3], js(tn[$3]) } END { if (!n) printf "["; print "]" }' $D/tags.tsv $D/tracks.tsv; exit 0;;
    play) tvctl play "$a" "$k";; shuf) tvctl shufalbum "$a";; all) tvctl playall;;
    next|prev|pause|resume|toggle|stop|shuffle|repeat|rescan) tvctl "$m";;
    jump) tvctl jump "$k";; seek) tvctl seek "$k";; fwd) tvctl seekfwd;; back) tvctl seekback;;
    lpcm) case "$v" in 1) : > /tmp/ub820music.lpcm; : > /conf/ub820music.lpcm;; 0) $BB rm -f /tmp/ub820music.lpcm /conf/ub820music.lpcm;; esac;;
    hires) case "$v" in 1) : > /tmp/ub820music.hires; : > /conf/ub820music.hires;; 0) $BB rm -f /tmp/ub820music.hires /conf/ub820music.hires;; esac;;
    *) json_hdr; printf '{"err":"unknown"}\n'; exit 0;;
  esac
  json_hdr; printf '{"ok":1}\n'; exit 0; }
# (2026-11-30: the Music web page itself is emitted by media.cgi, with the Video page's nav and styles)

# ---------------------------------------------------------------- dispatch
case "$1" in
  index) shift; index "$@";;
  ensure) ix_ensure;;   # media.cgi --index (nasmount.sh, after shares are mounted, also at boot): restore only
  save) ix_save;;       # keep the current library in flash now (by hand)
  feed) shift; feed "$@";;
  run) shift; run "$@";;
  play) shift; play_album "$@";;
  playall) setq < $D/tracks.tsv && play_q 0 "${2:-1}";;
  playartist) tvctl playartist "$2" "$3";;
  next|prev|pause|resume|toggle|stop|jump|seek|seekrel|shuffle|repeat) ctl_cmd "$@";;
  status) status;;
  tv) shift; tv "$@";;
  tvctl) shift; tvctl "$@";;
  locked) shift; locked "$@";;
  cgi) cgi;;
  *) echo "usage: $0 index|play AID [K] [1]|next|prev|pause|resume|stop|status|..." >&2; exit 1;;
esac
