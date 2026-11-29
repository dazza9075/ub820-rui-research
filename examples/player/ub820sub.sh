#!/bin/busybox sh
# ub820sub.sh - subtitle track selection for the native player. ONE implementation for all callers:
#   ub820run.sh (start / stop), ub820keys (remote SUBTITLE key: set next), media.cgi (?sub=ID|next|none).
# Usage:
#   ub820sub.sh start SEL [POS]    select SEL for a new run at film position POS (synchronous; no OSD message).
#                                  The caller's pid ($PPID = ub820run.sh) becomes the owner: extractors stop with it.
#   ub820sub.sh set SEL|next|prev  user switch: OSD message + info line at once, the track itself after 0.7 s without
#                                  a newer press (so cycling through 25 tracks starts one extractor, not 25)
#   ub820sub.sh stop               stop the extractor (ub820run.sh cleanup; the cache stays for a later seek)
#   ub820sub.sh seek POS           in-session seek: the current choice again from film position POS (no OSD message)
#   ub820sub.sh list               "ID<TAB>label" per choice, "none" first; the current one is marked with " *"
# SEL / ID: none | N (embedded subtitle stream N = ffmpeg 0:s:N) | xK (sidecar file K) | /path/to/file.srt|.vtt|.ass
# Files:
#   /tmp/ub820run.subtracks  track list (ub820run.sh): "N codec lang text|bitmap [title]" / "xK codec lang file PATH"
#   /tmp/ub820sub.sel        current choice (ID)            /tmp/ub820sub.src    the file subovl shows ("" = off)
#   /tmp/ub820sub.state      info-panel line                /tmp/ub820osd.msg    OSD feedback (subovl shows it 4 s)
#   /tmp/ub820sub/           extraction cache of the current film: <key>.<N>.srt|.bsub + .meta (subdump)
#   /tmp/ub820sub.pid        running subdump                /tmp/ub820sub.owner  ub820run.sh pid
#   /tmp/ub820run.cur line 3 = the choice as ub820run.sh arg 4 (N / none / sidecar path), so seeks keep it
# Extraction: subdump (text -> SRT, PGS/DVD -> BSUB), pinned to CPU 2 + nice 10, paced <= 3x real time and <= 90 s
# ahead of the playhead, started at the current position (a cache that already covers it is reused / resumed).
B=/bin/busybox; BIN=${UB820_BIN:-/tmp}
L=/tmp/ub820run.subtracks; SELF=/tmp/ub820sub.sel; SRC=/tmp/ub820sub.src; STATE=/tmp/ub820sub.state
MSG=/tmp/ub820osd.msg; CACHE=/tmp/ub820sub; PIDF=/tmp/ub820sub.pid; OWN=/tmp/ub820sub.owner; CUR=/tmp/ub820run.cur
exec 9>/tmp/ub820sub.lock
lock(){ $B flock 9; }; unlock(){ $B flock -u 9; }
wr(){ printf '%s\n' "$2" > "$1.new" && $B mv "$1.new" "$1"; }      # atomic small-file write
langname(){ case "$1" in
  eng|en) echo English;; fre|fra|fr) echo French;; ger|deu|de) echo German;; spa|es) echo Spanish;; ita|it) echo Italian;;
  dut|nld|nl) echo Dutch;; por|pt) echo Portuguese;; swe|sv) echo Swedish;; nor|nob|nno|no) echo Norwegian;; dan|da) echo Danish;;
  fin|fi) echo Finnish;; pol|pl) echo Polish;; rus|ru) echo Russian;; cze|ces|cs) echo Czech;; hun|hu) echo Hungarian;;
  gre|ell|el) echo Greek;; heb|he) echo Hebrew;; ara|ar) echo Arabic;; chi|zho|zh) echo Chinese;; jpn|ja) echo Japanese;;
  kor|ko) echo Korean;; tur|tr) echo Turkish;; rum|ron|ro) echo Romanian;; hrv|scr|hr) echo Croatian;; slv|sl) echo Slovenian;;
  slo|slk|sk) echo Slovak;; bul|bg) echo Bulgarian;; ice|isl|is) echo Icelandic;; srp|scc|sr) echo Serbian;; ukr|uk) echo Ukrainian;;
  tha|th) echo Thai;; vie|vi) echo Vietnamese;; hin|hi) echo Hindi;; ind|id) echo Indonesian;; may|msa|ms) echo Malay;;
  est|et) echo Estonian;; lav|lv) echo Latvian;; lit|lt) echo Lithuanian;; cat|ca) echo Catalan;; baq|eus) echo Basque;;
  glg) echo Galician;; per|fas) echo Persian;; ""|und) echo "";; *) echo "$1";; esac; }
# list entries: "ID<TAB>label<TAB>detail" (label = "English", detail = "DVD bitmap" ...)
entries(){ [ -s $L ] || return 0
  while read -r id codec lang kind rest; do
    [ -n "$id" ] || continue
    n=$(langname "$lang")
    case "$kind" in
      file) [ -n "$n" ] || n="External"; d="external ${codec}";;
      bitmap) case "$codec" in dvd_subtitle) d="DVD bitmap";; hdmv_pgs_subtitle) d="Blu-ray PGS";; *) d="$codec bitmap";; esac
              [ -n "$rest" ] && [ ${#rest} -le 30 ] && n="${n:-Track $((id+1))} - $rest";;   # long titles = release names
      *) case "$codec" in subrip|srt) d="SRT text";; ass|ssa) d="ASS text";; mov_text) d="MP4 text";; *) d="$codec text";; esac
         [ -n "$rest" ] && [ ${#rest} -le 30 ] && n="${n:-Track $((id+1))} - $rest";;
    esac
    [ -n "$n" ] || n="Track $((id+1))"
    printf '%s\t%s\t%s\n' "$id" "$n" "$d"
  done < $L; }
cur_sel(){ s=$($B cat $SELF 2>/dev/null); echo "${s:-none}"; }
# canonical ID of a SEL (path -> its xK entry if listed)
canon(){ case "$1" in ""|none|off) echo none; return;; esac
  case "$1" in x[0-9]*) case "${1#x}" in *[!0-9]*) ;; *) echo "$1"; return;; esac;; esac
  case "$1" in *[!0-9]*) ;; *) echo "$1"; return;; esac
  [ -r "$1" ] || { echo none; return; }
  k=$($B awk -v p="$1" '$4=="file"{ q=$0; for(i=1;i<=4;i++) sub(/^[^ ]* /,"",q); if(q==p){print $1; exit} }' $L 2>/dev/null)
  [ -n "$k" ] && { echo "$k"; return; }
  n=$($B grep -c ' file ' $L 2>/dev/null); x=$(echo "$1" | $B sed 's/.*\.//' | $B tr A-Z a-z)   # not listed: add it
  echo "x${n:-0} $x und file $1" >> $L; echo "x${n:-0}"; }
pos_now(){ b=$($B cat /tmp/ub820run.base 2>/dev/null); p=$($B sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status 2>/dev/null)
  $B grep -q 'state=\(playing\|draining\)' /tmp/ub820play.status 2>/dev/null || p=0
  $B awk -v b="${b:-0}" -v p="${p:-0}" 'BEGIN{printf "%.1f", b+p}'; }
kill_extract(){ p=$($B cat $PIDF 2>/dev/null); $B rm -f $PIDF; [ -n "$p" ] || return 0
  [ "$($B cat /proc/$p/comm 2>/dev/null)" = subdump ] || return 0
  $B kill "$p" 2>/dev/null; i=0; while [ $i -lt 20 ] && [ -d /proc/$p ]; do $B usleep 100000; i=$((i+1)); done
  [ -d /proc/$p ] && $B kill -9 "$p" 2>/dev/null; return 0; }
# describe ID: sets LBL (OSD) and DET (panel detail); position k/n among all tracks
describe(){ LBL="Subtitles: off"; DET=""; [ "$1" = none ] && return 0
  E=$(entries); n=$(printf '%s\n' "$E" | $B grep -c .)
  k=$(printf '%s\n' "$E" | $B awk -F'\t' -v id="$1" '$1==id{print NR; exit}')
  [ -n "$k" ] || { LBL="Subtitles: on"; return 0; }
  nm=$(printf '%s\n' "$E" | $B sed -n "${k}p" | $B cut -f2); DET=$(printf '%s\n' "$E" | $B sed -n "${k}p" | $B cut -f3)
  LBL="Subtitles: $nm ($k/$n)"; }
# make ID the shown source at film position POS (extract / reuse cache). Lock held by the caller.
apply(){ id=$1; pos=$2; kill_extract
  F=$($B sed -n 1p $CUR 2>/dev/null); OWNER=$($B cat $OWN 2>/dev/null)
  case "$id" in
    none) wr $SRC ""; return 0;;
    x*) LN=$($B awk -v i="$id" '$1==i' $L); P=$(echo "$LN" | $B sed 's/^[^ ]* [^ ]* [^ ]* [^ ]* //')
        case "$P" in *.[sS][rR][tT]|*.[vV][tT][tT]) wr $SRC "$P"; return 0;; esac
        IN="$P"; T=0; EXT=srt; KEYSRC="$P";;                                   # .ass/.ssa sidecar: convert via subdump
    *)  LN=$($B awk -v i="$id" '$1==i' $L); [ -n "$LN" ] || { wr $SRC ""; return 1; }
        IN="$F"; T=$id; EXT=srt; echo "$LN" | $B grep -q ' bitmap' && EXT=bsub; KEYSRC="$F";;
  esac
  [ -x $BIN/subdump ] || { echo "ub820sub: $BIN/subdump missing" >&2; wr $SRC ""; return 1; }
  $B mkdir -p $CACHE
  K=$(printf '%s|%s' "$KEYSRC" "$($B stat -c %s "$KEYSRC" 2>/dev/null)" | $B md5sum | $B cut -c1-12)
  FK=$(printf '%s|%s' "$F" "$($B stat -c %s "$F" 2>/dev/null)" | $B md5sum | $B cut -c1-12)
  for o in $CACHE/*; do [ -e "$o" ] || continue; case "${o##*/}" in "$K".*|"$FK".*) ;; *) $B rm -f "$o";; esac; done   # other films: drop
  OUT=$CACHE/$K.$T.$EXT; M=$($B cat "$OUT.meta" 2>/dev/null)
  MF=$(echo "$M" | $B sed -n 's/.*from=\([0-9.]*\).*/\1/p'); MU=$(echo "$M" | $B sed -n 's/.*upto=\([0-9.e+]*\).*/\1/p'); MD=$(echo "$M" | $B sed -n 's/.*done=\([01]\).*/\1/p')
  MODE=fresh
  if [ -s "$OUT" ] && [ -n "$MF" ] && [ -n "$MU" ]; then
    MODE=$($B awk -v f="$MF" -v u="$MU" -v d="${MD:-0}" -v p="$pos" 'BEGIN{ if(f<=p+1 && (d==1 || p<=u-3)) print (d==1 ? "cached" : "resume"); else print "fresh" }')
  fi
  wr $SRC "$OUT"
  [ "$MODE" = cached ] && { echo "ub820sub: $id: cached $OUT" >&2; return 0; }
  if [ -n "$OWNER" ] && ! [ -d /proc/$OWNER ]; then echo "ub820sub: owner $OWNER gone: not extracting" >&2; return 0; fi
  RL=""; [ -x $BIN/runlow ] && RL="$BIN/runlow -c 0x4 -n 10"
  if [ "$MODE" = resume ]; then A="--append --from $MU"
  else A="--from $($B awk -v p="$pos" 'BEGIN{x=p-10; if(x<0)x=0; printf "%.1f", x}')"; $B rm -f "$OUT" "$OUT.meta"; fi
  [ "$EXT" = srt ] && [ "$MODE" = fresh ] && : > "$OUT"                       # subovl: an empty file, not "missing"
  echo "ub820sub: $id: $MODE extraction -> $OUT ($A)" >&2
  $B setsid $RL $BIN/subdump --in "$IN" --track $T --out "$OUT" $A ${OWNER:+--owner $OWNER} >> /tmp/subdump.log 2>&1 < /dev/null 9>&- &
  echo $! > $PIDF; }
# remember the choice for restarts (seek / session renewal): ub820run.cur line 3 = ub820run.sh arg 4
remember(){ case "$1" in x*) v=$($B awk -v i="$1" '$1==i' $L | $B sed 's/^[^ ]* [^ ]* [^ ]* [^ ]* //');; *) v=$1;; esac
  [ -f $CUR ] || return 0
  $B awk -v v="$v" 'NR==3{print v; next} {print} END{if(NR<3){for(i=NR+1;i<3;i++) print ""; print v}}' $CUR > $CUR.s && $B mv $CUR.s $CUR; }
state(){ describe "$1"; wr $STATE "$LBL${DET:+ $(printf '\302\267') $DET}"; }

cmd=$1; shift
case "$cmd" in
  start)
    lock; [ -n "$PPID" ] && echo "$PPID" > $OWN; : > /tmp/subdump.log
    id=$(canon "$1"); wr $SELF "$id"; state "$id"
    apply "$id" "${2:-0}"; unlock;;
  set)
    lock; cs=$(cur_sel)
    case "$1" in
      next|prev) IDS=$( { echo none; entries | $B cut -f1; } )
        id=$(printf '%s\n' "$IDS" | $B awk -v c="$cs" -v d="$1" '{a[NR]=$0; if($0==c) k=NR} END{ if(!k) k=1; if(d=="next") k=k%NR+1; else k=(k+NR-2)%NR+1; print a[k] }');;
      *) id=$(canon "$1");;
    esac
    wr $SELF "$id"; state "$id"; describe "$id"; wr $MSG "$LBL"; remember "$id"
    [ "$id" != "$cs" ] && wr $SRC ""                                            # old track off at once
    G=$(( $($B cat /tmp/ub820sub.gen 2>/dev/null || echo 0) + 1 )); echo $G > /tmp/ub820sub.gen
    unlock
    echo "ub820sub: set $1 -> $id ($LBL)" >&2
    ( $B usleep 700000; lock; [ "$($B cat /tmp/ub820sub.gen 2>/dev/null)" = "$G" ] && [ "$(cur_sel)" = "$id" ] && apply "$id" "$(pos_now)"; unlock ) \
      < /dev/null > /dev/null 2>> /tmp/subovl.log &      # own log: the caller (ssh, CGI) may be gone by then
    ;;
  stop) lock; kill_extract; unlock;;
  # seek-polish (2026-11-29): in-session seek (ub820run.sh --seek): the same choice, extracted from the new position
  seek) lock; id=$(cur_sel); [ -n "$id" ] && [ "$id" != none ] && apply "$id" "${1:-0}"; unlock;;
  list) c=$(cur_sel); printf 'none\tOff%s\n' "$([ "$c" = none ] && echo ' *')"
        entries | while IFS="	" read -r i n d; do printf '%s\t%s%s%s\n' "$i" "$n" "${d:+ ($d)}" "$([ "$i" = "$c" ] && echo ' *')"; done;;
  *) echo "usage: $0 start SEL [POS] | set SEL|next|prev | stop | list" >&2; exit 1;;
esac
exit 0
