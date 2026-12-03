#!/bin/busybox sh
# ub820run.subs.sh — ub820run.sh + text subtitles drawn by subovl on the UI plane (LOSD0). Otherwise identical.
# Usage: ub820run.subs.sh <file> [audio_track_index|none] [start_seconds] [subtitle_track|none|auto|/path/file.srt]
#   arg 4 (default none = same behaviour as ub820run.sh):
#     N       subtitle stream N of the file (ffmpeg 0:s:N, counting ALL subtitle streams; list in /tmp/ub820run.subtracks)
#             text (subrip/ass/ssa/mov_text/webvtt) and bitmap (Blu-ray PGS, DVD) tracks; extracted from the current
#             position by subdump (ub820sub.sh; cached per film), switched live by the SUBTITLE key / web remote.
#     xK      sidecar subtitle file K (listed in /tmp/ub820run.subtracks: .srt/.vtt/.ass/.ssa next to the media)
#     auto    a sidecar <file>.srt / .vtt next to the media if present, else the first English text stream, else the
#             first text stream (bitmap tracks only on request)
#     PATH    an external .srt / .vtt / .ass file
#   Subtitles are drawn on the 4K route too (default since 2026-11-28; UB820_SUBS_4K=0 turns them off there).
#   UB820_SUBOPT = extra subovl options, e.g. "--size 60 --offset -0.4". subovl logs to /tmp/subovl.log.
#   Probes with the static ffmpeg, then pipes a 188-byte MPEG-TS into ub820play:
#     video: MPEG-1/2, H.264, HEVC, VC-1 -> copied (hardware decode); anything else -> software-decoded and
#            re-encoded to MPEG-2 on the fly (fine for SD, ~real time at 720p).
#     audio: AAC / AC-3 / E-AC-3 / MP2 / MP3 -> copied; DTS, DTS-HD, TrueHD, FLAC, Vorbis, Opus, PCM ... -> AC-3 5.1 640k
#            (vcavsrv's codec table cannot select DTS/TrueHD; see findings/vcav-audio.md).
#     routing: --hd (DIVX use case, home kept alive) for <= 1080p SDR, --4k (4KOTT, home torn down, homerestore after)
#              for bigger / HDR / DivX-hardware files (HD route block; UB820_ROUTE=hd|4k, /conf/ub820.no_hdroute = off).
# Env: UB820_BIN (dir with ffmpeg/ub820play, default /tmp), UB820_DRY=1 (print the pipeline only).
BB=/bin/busybox; BIN=${UB820_BIN:-/tmp}; FF=$BIN/ffmpeg; PL=$BIN/ub820play
FFX=$FF; [ -n "${UB820_NICE:-}" ] && FFX="$BB nice -n $UB820_NICE $FF"   # the streaming ffmpeg(s)
export LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib
# ---- seek-polish BEGIN (2026-11-29; findings/seek-polish.md): "ub820run.sh --seek POS" = in-session seek helper.
# The running launcher writes /tmp/ub820run.seekcmd (line 1 the film, line 2 its ffmpeg command with @SS@ for the
# position, line 3 its pid). The helper starts that ffmpeg at POS into a FIFO and tells ub820play "reopen FIFO GEN":
# same vcavsrv session, same HDMI mode, no home restore, no new probe. Exit 0 = handed over (if ub820play then fails
# it exits rc 14 and the launcher restarts at POS itself); 1 = not possible (caller does the classic stop + restart).
# "ub820run.sh --aswitch PID CODEC" (ub820keys AUDIO key, media.cgi ?sw=): an audio track switch. Default: an in-session
# seek to the current position on the new track (a fresh decoder start at a keyframe). The old way, AUDIO STOP/PLAY
# on the running stream, halted the 4K HEVC decode ~10 s later on 2001 (both directions, 2026-11-29; ub820play now
# falls back to the previous track if that happens). Line 4 of the seek file: aswitch=reopen|avd (UB820_ASWITCH).
# ctl FIFO write that cannot hang: a FIFO left behind by a killed player has no reader, and a plain "echo > ctl"
# then blocks for good (seen 2026-11-29 after a watchdog kill)
ctlw(){ ( echo "$1" > /tmp/ub820play.ctl ) & _w=$!; _i=0
  while kill -0 $_w 2>/dev/null && [ $_i -lt 20 ]; do $BB usleep 100000; _i=$((_i+1)); done
  kill -0 $_w 2>/dev/null && { kill $_w 2>/dev/null; return 1; }; return 0; }
# ---- auto lossless BEGIN (G4, 2026-11-30; findings/hd-audio-output.md 11.1 item 4) ----
# Lossless passthrough (DTS / TrueHD copied) follows the Panasonic Setup's digital audio output, read READ-ONLY from
# mocserver's key store in /proc/<mocserver>/mem: entry = 0x18bd78 + key*28 + bank*0x12bec (bank = int @0x19e7ec),
# fields NOW / RRV / WORK; the getter (mocserver 0x65b04) returns WORK. Keys: 0x1b6 ASET_DTS_MODE, 0x1b8
# ASET_DOLBY_DIGITAL_HD_MODE (TrueHD), 0x1b9 ASET_DTS_HD_MODE; values 0 PCM, 1 Bitstream, 2 off (AVIOLIB chooser).
# Only for the analysed mocserver build (md5 of /proc/<pid>/exe); NOW != WORK or any odd value = unknown (prints
# nothing = no automatic lossless). Nothing is ever written. "ub820run.sh --llsetup" prints "<DTS> <TrueHD> <DTS-HD>".
ll_setup(){
  _p=$($BB pidof mocserver); _p=${_p%% *}; [ -n "$_p" ] || return 0
  [ "$($BB md5sum /proc/$_p/exe 2>/dev/null | $BB cut -d' ' -f1)" = 8bed2caec0e454fc632f41cc52af2510 ] || return 0
  _bk=$($BB dd if=/proc/$_p/mem bs=4 skip=$((0x19e7ec / 4)) count=1 2>/dev/null | $BB hexdump -v -e '1/4 "%d"')
  case "$_bk" in 0|1) ;; *) return 0;; esac
  _o=""; for _k in 0x1b6 0x1b8 0x1b9; do
    _v=$($BB dd if=/proc/$_p/mem bs=4 skip=$(( (0x18bd78 + _k * 28 + _bk * 0x12bec) / 4 )) count=3 2>/dev/null |
      $BB hexdump -v -e '3/4 "%d " "\n"' | $BB awk '$1 == $3 && $3 >= 0 && $3 <= 2 {print $3}')
    [ -n "$_v" ] || return 0; _o="$_o $_v"; done
  echo $_o; }
if [ "$1" = --llsetup ]; then ll_setup; exit 0; fi
# ---- auto lossless END (part 1) ----
if [ "$1" = --aswitch ]; then
  SC=/tmp/ub820run.seekcmd
  if [ -s $SC ] && $BB grep -q '^aswitch=reopen' $SC && $BB grep -q 'state=playing' /tmp/ub820play.status 2>/dev/null &&
     ! $BB grep -q 'state=playing-paused' /tmp/ub820play.status; then
    _b=$($BB cat /tmp/ub820run.base 2>/dev/null); _p=$($BB sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status)
    POS=$($BB awk -v b="${_b:-0}" -v p="${_p:-0}" 'BEGIN{printf "%.1f", b+p}'); ASW="$2 $3"; set -- --seek "$POS" "$2" "$3"
  else [ -p /tmp/ub820play.ctl ] || exit 1; ctlw "audio $2 $3"; exit 0; fi
fi
if [ "$1" = --seek ]; then
  sfail(){ [ -n "${ASW:-}" ] && [ -p /tmp/ub820play.ctl ] && { ctlw "audio $ASW"; exit 0; }; exit 1; }   # aswitch: old way
  POS=$2; SC=/tmp/ub820run.seekcmd; SA=""; [ -n "$3" ] && [ -n "$4" ] && SA=" $3 $4"   # optional: new audio PID + codec
  # "base" = the current start position (ub820play's warm-up start restarts there)
  [ "$POS" = base ] && { POS=$($BB cat /tmp/ub820run.base 2>/dev/null); POS=${POS:-0}; }
  [ -s $SC ] && [ -p /tmp/ub820play.ctl ] && $BB pidof ub820play >/dev/null || sfail
  SF=$($BB sed -n 1p $SC); ST=$($BB sed -n 2p $SC); SO=$($BB sed -n 3p $SC)
  [ -n "$ST" ] && [ -d "/proc/$SO" ] && $BB grep -q 'state=playing\|state=draining' /tmp/ub820play.status || sfail
  exec 8>/tmp/ub820run.seek.lock; $BB flock 8              # one seek at a time
  G=$(( $($BB cat /tmp/ub820run.seekgen 2>/dev/null || echo 0) + 1 )); echo $G > /tmp/ub820run.seekgen
  FI=/tmp/ub820play.in.$G; $BB rm -f $FI; $BB mkfifo $FI || sfail
  OP=$($BB cat /tmp/ub820run.seekpid 2>/dev/null)
  F=$SF; CMD=$(printf '%s' "$ST" | $BB sed "s/@SS@/$POS/g")
  ( eval "exec $CMD" > $FI 2>> /tmp/ub820run.seek.log < /dev/null 8>&- ) & NP=$!   # 8>&-: the lock stays ours
  echo $NP > /tmp/ub820run.seekpid
  OB=$($BB cat /tmp/ub820run.base 2>/dev/null)
  echo "$POS" > /tmp/ub820run.base.k && $BB mv -f /tmp/ub820run.base.k /tmp/ub820run.base
  ctlw "reopen $FI $G$SA" || { kill $NP 2>/dev/null; echo "${OB:-0}" > /tmp/ub820run.base; $BB rm -f $FI; sfail; }
  echo "ub820run --seek: #$G to ${POS}s${SA:+ audio$SA} (ffmpeg $NP)" >> /tmp/ub820run.seek.log
  # wait for the player's answer (status seek=G:ok|failed|refused); the old helper ffmpeg ends with EPIPE by itself
  i=0; R=""; while [ $i -lt 120 ]; do R=$($BB sed -n "s/.* seek=$G:\([a-z]*\).*/\1/p" /tmp/ub820play.status 2>/dev/null)
    case "$R" in ok|failed|refused) break;; esac; $BB usleep 100000; i=$((i+1)); done
  echo "ub820run --seek: #$G $R after $((i/10)).$((i%10)) s" >> /tmp/ub820run.seek.log
  [ -n "$OP" ] && [ "$OP" != "$NP" ] && kill "$OP" 2>/dev/null
  # read-ahead buffer: the session's first ub820buf (in the main pipeline, not a seek helper) never sees EPIPE (ub820play
  # keeps that pipe open) and would hold its RAM ring until the film ends: once the new stream is in, end every other one
  [ "$R" = ok ] && for _p in $($BB pidof ub820buf); do [ "$_p" != "$NP" ] && kill "$_p" 2>/dev/null; done
  $BB rm -f $FI                                            # the open fds keep the FIFO alive; the name is not needed
  if [ "$R" = refused ]; then kill $NP 2>/dev/null; echo "${OB:-0}" > /tmp/ub820run.base; sfail; fi
  # subtitles: re-extract from the new position (keeps the choice, no OSD message)
  [ -r $BIN/ub820sub.sh ] && $BB sh $BIN/ub820sub.sh seek "$POS" 2>> /tmp/subovl.log 8>&-
  exit 0
fi
# ---- seek-polish END ----
F="$1"; AT="${2:-0}"; SS="${3:-}"; ST="${4:-none}"; STARG="$ST"
[ -r "$F" ] || { echo "usage: $0 <file> [audio_track|none] [start_s] [sub_track|none|auto|file.srt]" >&2; exit 1; }
# ---- pre-play Wi-Fi check BEGIN (2026-11-30, findings/wifi-steering.md): on 2.4 GHz at a film start, run
# "wifisteer once" (kicks to the best 5 GHz node of the SSID if one is usable). It refuses while ub820play/ffmpeg run,
# so it goes before the first probe. On 5 GHz it costs one status query (no scan, no delay). Never killed or timed out:
# a kick cut short would leave the driver on SETBAND 1. Off: UB820_STEER=0 or /conf/ub820.nosteer; skipped when
# wifisteer is missing. UB820_WIFISTEER = another binary (tests).
WSB=${UB820_WIFISTEER:-$BIN/wifisteer}
if [ -z "${UB820_DRY:-}" ] && [ "${UB820_STEER:-1}" != 0 ] && [ -x "$WSB" ] && [ ! -f /conf/ub820.nosteer ] &&
   "$WSB" status 2>/dev/null | $BB grep -q '(2.4 GHz)'; then
  WSC=$($BB head -c 2 /conf/ub820.wifi_country 2>/dev/null); case "$WSC" in [A-Z0-9][A-Z0-9]) ;; *) WSC= ;; esac
  echo "ub820run: Wi-Fi on 2.4 GHz at the film start: wifisteer once" >&2
  WS_COUNTRY=$WSC "$WSB" once >> /tmp/wifisteer.log 2>&1
  echo "ub820run: Wi-Fi now: $("$WSB" status 2>/dev/null)" >&2
fi
# ---- pre-play Wi-Fi check END ----
INFO=$($FF -hide_banner -i "$F" 2>&1)
# ---- info panel text (subovl shows it on PLAYBACK INFO): /tmp/ub820run.info = title, video, subtitles;
#      /tmp/ub820run.ainfo = "<track>\t<description>" per audio track. Latin-1 only (the overlay font).
adesc(){ # $1 = ffmpeg "Stream ... Audio:" line
  _c=$(echo "$1" | $BB sed -n 's/.*Audio: \([a-z0-9_]*\).*/\1/p'); _p=$(echo "$1" | $BB sed -n 's/.*Audio: [a-z0-9_]* (\([^)]*\)).*/\1/p')
  _hz=$(echo "$1" | $BB grep -oE '[0-9]+ Hz' | $BB head -1 | $BB cut -d' ' -f1); _ch=$(echo "$1" | $BB sed -n 's/.* Hz, \([^,]*\),.*/\1/p')
  case "$_c" in truehd) _n="Dolby TrueHD";; eac3) _n="Dolby Digital Plus";; ac3) _n="Dolby Digital";; dts) _n="DTS";; aac) _n=AAC;;
    flac) _n=FLAC;; mp3) _n=MP3;; mp2) _n=MP2;; opus) _n=Opus;; vorbis) _n=Vorbis;; pcm_*) _n=LPCM;; *) _n=$_c;; esac
  case "$_p" in *Atmos*|*DTS*|*TrueHD*) _n="$_p";; esac
  printf '%s %s \302\267 %s kHz' "$_n" "$_ch" "$($BB awk -v h="${_hz:-0}" 'BEGIN{printf "%g", h/1000}')"; }
: > /tmp/ub820run.ainfo
# ---- auto lossless (part 2): the lossless choice. Manual switch first: /tmp|/conf/ub820.lossless = on (wins),
# /tmp|/conf/ub820.lossless.off = off; neither = automatic: TrueHD tracks when Setup sends Dolby as Bitstream (0x1b8),
# DTS tracks when DTS and DTS-HD are Bitstream (0x1b6 + 0x1b9). UB820_LLAUTO=0 = no automatic lossless.
LLM=auto; LLTHD=0; LLDTS=0
if [ -f /tmp/ub820.lossless ] || [ -f /conf/ub820.lossless ]; then LLM=on
elif [ -f /tmp/ub820.lossless.off ] || [ -f /conf/ub820.lossless.off ]; then LLM=off
elif [ "${UB820_LLAUTO:-1}" = 0 ]; then LLM=off
elif ! echo "$INFO" | $BB grep -qE 'Stream #.*Audio: (truehd|dts)'; then :     # nothing lossless to play: no read
else LLS=$(ll_setup)
  if [ -n "$LLS" ]; then _d=${LLS%% *}; _h=${LLS##* }; _t=${LLS#* }; _t=${_t%% *}
    [ "$_t" = 1 ] && LLTHD=1; [ "$_d" = 1 ] && [ "$_h" = 1 ] && LLDTS=1
    echo "ub820run: lossless: automatic (Setup DTS/TrueHD/DTS-HD = $LLS; 1 = Bitstream): TrueHD $LLTHD, DTS $LLDTS" >&2
  else echo "ub820run: lossless: automatic, Setup unreadable: off" >&2; fi
fi
VL=$(echo "$INFO" | $BB grep -m1 'Stream #.*Video:')
[ -n "$VL" ] || { echo "no video stream" >&2; exit 2; }
VC=$(echo "$VL" | $BB sed -n 's/.*Video: \([a-z0-9_]*\).*/\1/p')
RES=$(echo "$VL" | $BB grep -oE '[0-9]{2,5}x[0-9]{2,5}' | $BB head -1); W=${RES%x*}; H=${RES#*x}
FPS=$(echo "$VL" | $BB grep -oE '[0-9.]+ fps' | $BB head -1 | $BB cut -d' ' -f1)
case "$VC" in
  mpeg1video|mpeg2video) CODEC=mpeg2; VOPT="-c:v copy";;
  h264) CODEC=h264; VOPT="-c:v copy";;
  hevc) CODEC=hevc; VOPT="-c:v copy";;
  vc1)  CODEC=vc1;  VOPT="-c:v copy";;
  *)    CODEC=mpeg2
        case "$FPS" in 23.98|24|25|29.97|30|50|59.94|60) R="";; *) R="-r 30000/1001";; esac
        # software MPEG-2 encode: 720p runs at ~2x real time on the 4 A53 cores, 1080p would be ~0.9x (2026-11-29, -O3 build
        # no faster). Anything wider than 1280 is converted at 1280 wide (the TV upscales). UB820_SWMAXW overrides.
        SC=""; [ "${W:-0}" -gt "${UB820_SWMAXW:-1280}" ] && SC="-vf scale=${UB820_SWMAXW:-1280}:-2 -sws_flags fast_bilinear"
        # 2026-11-29 benchmark (720p Xvid, 60 s): old -q:v 3 -g 15 = 1.22x real time; intra-only + fastint DCT + 8 slices
        # = 2.05x (the MPEG-2 encoder is the bottleneck, decode is ~10 %). UB820_SWOLD=1 = old settings.
        if [ "${UB820_SWOLD:-0}" = 1 ]; then VOPT="-c:v mpeg2video -q:v 3 -g 15 $R $SC"
        else VOPT="-c:v mpeg2video -q:v 5 -g 1 -bf 0 -dct fastint -slices 8 $R $SC"; fi;;
esac
# --- DivX agent block: MPEG-4 Part 2 (DivX 4/5/6, Xvid; NOT msmpeg4v3 = DivX 3) in hardware (2026-11-29,
# findings/divx-hw-and-encode.md 1.10). AVD video codec 5 through vcavsrv.m4 (vcav 0x25 -> AVD 5 + codec info on the
# play-only start). Copy, with: genpts (AVI has DTS only), unpack DivX packed B-frames, VOL headers in band at every
# keyframe (global-header MKV/MP4, and -ss). The MPEG-2 transcode set up above stays as the fallback ($M4SWVOPT) for
# a hardware start that fails (rc 8/9/11 before the first picture). UB820_M4HW=0 = always transcode.
M4HW=0; M4IN=""
if [ "$VC" = mpeg4 ] && [ "${UB820_M4HW:-1}" != 0 ] && [ -x $BIN/vcavsrv.m4 ]; then
  # MPEG-4 written by ffmpeg's own encoder (user data "Lavc"/"FFmpeg") WITH B-frames decodes with slice errors and
  # stalls on this decoder (2026-11-29: ~1 error/s); Xvid/DivX B-frames, Lavc without B-frames, qpel and GMC are clean.
  # Those stay on the transcode. Probe: the VOL's low_delay flag (0 = B-frames allowed; ffmpeg -debug pict on the
  # first frame) + the encoder user data next to the VOL. UB820_M4HW=2 = hardware anyway.
  M4HX=$($FF -nostdin -loglevel error -i "$F" -map 0:v:0 -c copy -bsf:v dump_extra -frames:v 1 -f rawvideo - 2>/dev/null |
    $BB head -c 4096 | $BB hexdump -v -e '1/1 "%02x"')
  M4LD=$($FF -nostdin -debug pict -i "$F" -map 0:v:0 -an -sn -frames:v 1 -f null - 2>&1 | $BB grep -o 'low_delay:[01]' | $BB head -1)
  if [ "${UB820_M4HW:-1}" != 2 ] && [ "$M4LD" = low_delay:0 ] && echo "$M4HX" | $BB grep -qE '000001b2(4c617663|46466d706567)'; then
    echo "ub820run: MPEG-4 from ffmpeg's encoder with B-frames: software transcode (hardware shows decode errors on these)" >&2
  else
    M4HW=1; M4SWVOPT=$VOPT; CODEC=mpeg4; M4IN="-fflags +genpts"
    VOPT="-c:v copy"      # the MPEG-4 bitstream filters are added after the matroska DTS rebuild below
  fi; M4HX=""
fi
# --- end DivX agent block ---
# ---- pulldown BEGIN (pulldown agent 2026-11-29; findings/divx-hw-and-encode.md section 1.15) ----
# Some 29.97 fps rips are 23.976 film with every 5th picture a near-duplicate (Bridge of Spies DVDScr, Quantum Leap):
# at 59.94 Hz that is a 2-2-2-4 vsync cadence (judder, "lower fps than it should be"). The duplicates are fully coded
# B- AND P-VOPs (no N-VOPs), so they cannot be dropped in the compressed domain. Fix: software decode -> fps (keeps
# the frame grid if a frame is missing) -> decimate (drops the most similar picture of every 5) -> 23.976 MPEG-2,
# which then goes out like any 23.976 film (24p/out-mode block and NTSC clock below).
# Detection: decimate's per-cycle block metric on three 4 s windows (30/50/70 % of the film, run in parallel): a window
# counts when >= 60 % of its cycles have one picture < 0.6x the next-lowest AND >= 85 % of those sit at one position.
# Pulldown = 2 of 3 windows. Cached per file in /tmp/ub820run.pdcache (seeks/renewals do not probe again).
# UB820_PULLDOWN: 0 = off, 1 = detect, 2 = force (any 29.97/30 software-path file <= UB820_PDMAXW wide, default 1024).
# Default: 1 if /tmp/ub820.pulldown exists, else 0 (off until checked on the TV). Needs an ffmpeg with decimate + fps.
PDM=${UB820_PULLDOWN:-$([ -f /tmp/ub820.pulldown ] && echo 1 || echo 0)}; PDO=""
case "$FPS" in 29.97) PDI=30000/1001; PDO=24000/1001; PDF=23.976;; 30) PDI=30; PDO=24; PDF=24;; *) PDM=0;; esac
case "$VC" in mpeg1video|mpeg2video|h264|hevc|vc1) PDM=0;; esac          # copied codecs: no software path to decimate in
[ "${W:-99999}" -gt "${UB820_PDMAXW:-1024}" ] && PDM=0                     # the transcode has to stay well above real time
if [ "$PDM" != 0 ] && ! $FF -hide_banner -h filter=decimate 2>/dev/null | $BB grep -q '^Filter decimate'; then
  echo "ub820run: pulldown: this ffmpeg has no decimate filter: off" >&2; PDM=0; fi
pd_probe(){ # $1 = start (s) -> "cycles clean mode": clean = lowest maxbdiff < 0.6 x the next-lowest, mode = most common slot
  $FF -nostdin -hide_banner -loglevel debug -noaccurate_seek -ss "$1" -i "$F" -map 0:v:0 -an -sn -dn -t 4 \
    -vf decimate=chroma=0 -f null - 2>&1 | $BB awk '
    function hx(s,  i, v) { v = 0; for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1; return v }
    function cyc(  i, lo, l2) { if (n == 5 && !bad) { lo = 1; for (i = 2; i <= 5; i++) if (m[i] < m[lo]) lo = i
        l2 = 0; for (i = 1; i <= 5; i++) if (i != lo && (!l2 || m[i] < m[l2])) l2 = i
        C++; if (m[l2] > 0 && m[lo] < 0.6 * m[l2]) { D++; h[lo]++ } } n = 0; bad = 0 }
    /frame drop:/ { cyc(); next }
    /maxbdiff=/ { s = $0; sub(/.*maxbdiff=/, "", s); sub(/[^0-9a-f].*/, "", s); n++; m[n] = hx(s); if (length(s) > 12) bad = 1 }
    END { cyc(); M = 0; for (i = 1; i <= 5; i++) if (h[i] > M) M = h[i]; printf "%d %d %d\n", C, D, M }'; }
PD=0
if [ "$PDM" = 2 ]; then PD=1
elif [ "$PDM" = 1 ]; then
  PDV=$(PDK="$F" $BB awk -F '\t' '$2 == ENVIRON["PDK"] { v = $1 } END { print v }' /tmp/ub820run.pdcache 2>/dev/null)
  if [ -z "$PDV" ]; then
    PDD=$(echo "$INFO" | $BB sed -n 's/.*Duration: \([0-9]*\):\([0-9]*\):\([0-9.]*\),.*/\1 \2 \3/p' | $BB head -1 | $BB awk '{printf "%d", $1*3600+$2*60+$3}')
    PDP=""; for pc in 30 50 70; do pd_probe $((${PDD:-0} * pc / 100)) > /tmp/ub820run.pd$pc & PDP="$PDP $!"; done
    wait $PDP
    PDS=$($BB cat /tmp/ub820run.pd30 /tmp/ub820run.pd50 /tmp/ub820run.pd70 2>/dev/null | $BB tr '\n' ' ')
    # 1 = pulldown, 0 = not, empty = fewer than 2 readable windows (not cached, plays as before)
    PDV=$(echo "$PDS" | $BB awk '{ for (i = 1; i + 2 <= NF; i += 3) if ($i >= 15) { r++; if ($(i+1) >= 0.6 * $i && $(i+2) >= 0.85 * $(i+1)) k++ } }
      END { if (k >= 2) print 1; else if (r >= 2) print 0 }')
    $BB rm -f /tmp/ub820run.pd30 /tmp/ub820run.pd50 /tmp/ub820run.pd70
    echo "ub820run: pulldown probe (cycles clean mode x3): $PDS-> ${PDV:-unknown}" >&2
    [ -n "$PDV" ] && printf '%s\t%s\n' "$PDV" "$F" >> /tmp/ub820run.pdcache
  fi
  PD=$PDV
fi
if [ "$PD" = 1 ]; then
  # software path (also replaces the hardware MPEG-4 choice above: those VOPs cannot be dropped without decoding)
  M4HW=0; M4IN=""; CODEC=mpeg2; FPS=$PDF
  PDVF="fps=$PDI,decimate"; [ -n "$SC" ] && PDVF="$PDVF,${SC#-vf }"
  # -copypriorss 0: at a -ss start the copied audio would otherwise begin at the keyframe before SS (2-6 s here) while the
  # decoded video begins at SS (audio leading video froze the picture before, see the VSTART note); now both start at SS
  VOPT="-vf $PDVF -c:v mpeg2video -q:v 5 -g 1 -bf 0 -dct fastint -slices 8 -r $PDO -copypriorss 0"
  echo "ub820run: pulldown: $PDI fps with 1-in-5 duplicates -> decimate -> $PDO MPEG-2 (UB820_PULLDOWN=0 = off)" >&2
fi
# ---- pulldown END ----
# raw elementary-stream input (no container timestamps): give ffmpeg a frame rate and synthesise PTS/DTS
RAWIN=""; if echo "$INFO" | $BB grep -qE '^Input #0, (hevc|h264|mpegvideo|mjpeg|cavsvideo),'; then
  TBR=$(echo "$VL" | $BB grep -oE '[0-9.]+ tbr' | $BB head -1 | $BB cut -d' ' -f1); [ -n "$TBR" ] && FPS=$TBR
  case "$FPS" in 23.98) FR=24000/1001;; 29.97) FR=30000/1001;; 59.94) FR=60000/1001;; "") FR=25;; *) FR=$FPS;; esac
  case "$FR" in */*) TSX="N*${FR#*/}/${FR%/*}/TB";; *) TSX="N/$FR/TB";; esac
  RAWIN="-framerate $FR"; [ "$VOPT" = "-c:v copy" ] && VOPT="-c:v copy -bsf:v setts=ts=$TSX"; fi
# VP9: hardware path rejects PLAY via raw TS (both use cases) -> software decode + MPEG-2 transcode (default branch)
# Routing (4KOTT or HD/DIVX): chosen per file after the audio setup, see "HD route" below.
MODE=--4k
# audio: map ALL audio tracks (max 4) so they can be switched live (ub820play ctl "audio <pid> <codec>");
# each goes on PID 0x1100+i, copied when vcavsrv can take it, else transcoded to AC-3. The start track is $AT.
AOPT="-an"; APL="--apid none"; DECOPT=""; AN=$(echo "$INFO" | $BB grep -c 'Stream #.*Audio:'); : > /tmp/ub820run.tracks
[ "$AN" -gt 4 ] && AN=4
[ -n "${UB820_MAXA:-}" ] && [ "$AN" -gt "$UB820_MAXA" ] && AN=$UB820_MAXA   # test knob: fewer audio tracks
if [ "$AT" != none ] && [ "$AN" -gt 0 ]; then
  [ "$AT" -ge "$AN" ] && AT=0
  AOPT=""; i=0
  while [ $i -lt $AN ]; do
    AL=$(echo "$INFO" | $BB grep 'Stream #.*Audio:' | $BB sed -n "$((i+1))p")
    C=$(echo "$AL" | $BB sed -n 's/.*Audio: \([a-z0-9_]*\).*/\1/p')
    LL=0; [ "$M4HW" != 1 ] && [ -x ${UB820_LLBIN:-$BIN/vcavsrv.lossless} ] && case "$LLM:$C" in   # DivX agent: no lossless build has the MPEG-4 patch
      on:*) LL=1;; auto:truehd) LL=$LLTHD;; auto:dts) LL=$LLDTS;; esac   # auto lossless (G4)
    case "$C" in
      dts)    if [ $LL = 1 ]; then X="copy"                 # patched vcavsrv: vcav 0x20+N -> AVD N
                # DTS-HD MA decodes as s32p (24 bit) in ffmpeg; core/HRA as fltp. AVD 0x10 = DTS-HD MA, 5 = DTS core.
                if echo "$AL" | $BB grep -qE 'DTS-HD MA|s32p'; then K=48; elif echo "$AL" | $BB grep -q 'DTS-HD HRA'; then K=46; else K=37; fi
                C2=1; else C2=0; fi;;
      truehd) if [ $LL = 1 ]; then X="copy"; K=38; C2=1; else C2=0; fi;;
      *) C2=0;;
    esac
    [ "$C2" = 1 ] && USE_LL=1
    [ "$C2" = 1 ] && [ -z "${LL1:-}" ] && LL1="$C:$K"   # audio switching: first lossless track (picks the vcavsrv build)
    [ "$C2" = 1 ] || [ "$K" = 1 ] || NONAC3=1                # ... and whether a lossy track is not AC-3
    [ "$C2" = 1 ] || case "$C" in
      # AAC is decoded by the player, but vcavsrv reports "PCM, no layout" and mocserver then sends 2ch PCM (downmix).
      # Multichannel AAC -> Dolby Digital 5.1 keeps the surround (2026-11-29; AAC is lossy already). Stereo AAC is copied.
      # ---- audio-fix BEGIN (2026-11-29; findings/format-compat.md "Track switching"): copy only plain AAC-LC mono/stereo.
      # 2001's HE-AAC commentary (ADTS says LC 24 kHz + SBR) copied: starting on it played, but switching to it from the
      # AC-3 track gave "ABB underflow" + a decoder halt ~9 s later = playback ended (user, 2026-11-29). HE-AAC / HE-AACv2 /
      # other AAC profiles -> AC-3 like any other codec (2.0 or 5.1). UB820_AACCOPY=all = old rule (copy any stereo AAC).
      # The device's ffmpeg prints no AAC profile ("Audio: aac, 48000 Hz"): look at the first frame's ADTS header instead.
      # HE-AAC signals SBR implicitly there: object type LC at HALF the stream's rate (2001: LC 24 kHz, stream 48 kHz).
      aac)  _lc=0; if [ "${UB820_AACCOPY:-lc}" = all ]; then _lc=1
            elif echo "$AL" | $BB grep -qE 'Hz, (mono|stereo|1 channels|2 channels)' && ! echo "$AL" | $BB grep -q 'HE-AAC'; then
              _ah=$($FF -nostdin -loglevel error -i "$F" -map 0:a:$i -c copy -frames:a 1 -f adts - 2>/dev/null | $BB head -c 4 | $BB hexdump -v -e '1/1 "%02x"')
              _hz=$(echo "$AL" | $BB grep -oE '[0-9]+ Hz' | $BB head -1 | $BB cut -d' ' -f1)
              _lc=$($BB awk -v h="$_ah" -v hz="${_hz:-0}" 'BEGIN{ if(length(h) < 6 || substr(h,1,3) != "fff"){ print 0; exit }
                b = index("0123456789abcdef", substr(h,5,1)) - 1; c = index("0123456789abcdef", substr(h,6,1)) - 1; v = b * 16 + c
                split("96000 88200 64000 48000 44100 32000 24000 22050 16000 12000 11025 8000", r, " ")
                print (int(v / 64) == 1 && r[int(v / 4) % 16 + 1] == hz) ? 1 : 0 }')
              [ "$_lc" = 1 ] || echo "ub820run: audio $i: AAC is not plain AAC-LC (ADTS ${_ah:-none}, ${_hz:-?} Hz): AC-3" >&2
            fi
            if [ "$_lc" = 1 ]; then K=0; X="copy"
            else K=1; CH=6; echo "$AL" | $BB grep -qE 'Hz, (mono|stereo|1 channels|2 channels)' && CH=2
                 X="ac3 -b:a:$i 640k -ar:a:$i 48000 -ac:a:$i $CH"; fi;;
      # ---- audio-fix END ----
      ac3)  K=1; X="copy";;
      eac3) K=8; X="copy";;
      mp2|mp3) K=2; X="copy";;
      *)    K=1; CH=6; echo "$AL" | $BB grep -qE ' (mono|stereo|2 channels)' && CH=2
            X="ac3 -b:a:$i 640k -ar:a:$i 48000 -ac:a:$i $CH"
            # DTS-HD MA/HRA/X: decode only the DTS core for the AC-3 re-encode (the full XLL decode is CPU-heavy
            # and its bursts made the video stutter every ~5 s, 2026-11-28)
            [ "$C" = dts ] && [ "${UB820_DTSFULL:-0}" = 0 ] && DECOPT="-core_only 1";;
    esac
    PID=$((4352+i)); AOPT="$AOPT -map 0:a:$i -c:a:$i $X -streamid $((i+1)):$PID"
    LANG=$(echo "$AL" | $BB sed -n 's/.*Stream #0:[0-9]*\(([a-z]*)\)\{0,1\}.*/\1/p')
    printf '%s 0x%x %s %s %s\n' "$i" "$PID" "$K" "$C" "$LANG" >> /tmp/ub820run.tracks
    if [ "$C2" = 1 ]; then OD="bitstream (lossless)"; else case "$X" in
      copy) case "$C" in ac3|eac3) OD="bitstream";; *) OD="decoded to PCM";; esac;;
      *) OD="converted to Dolby Digital $([ "$CH" = 2 ] && echo 2.0 || echo 5.1)";; esac; fi
    printf '%s\tAudio %s/%s%s: %s \302\273 %s\n' "$i" "$((i+1))" "$AN" "${LANG:+ $LANG}" "$(adesc "$AL")" "$OD" >> /tmp/ub820run.ainfo
    [ $i = "$AT" ] && { AC=$C; ACODEC=$K; APL="--apid $(printf 0x%x $PID) --acodec $K"; }
    i=$((i+1))
  done
fi
# Lossless mode: the patched vcavsrv must also REPORT the real coding type to mocserver, else mocserver outputs it as
# 2ch PCM (findings/hd-audio-output.md, P1 @0x66b2). One binary per format, picked by the starting track:
#   TrueHD -> vcavsrv.ll_thd (CT 6)   DTS-HD MA -> ll_ma (CT 8)   DTS-HD HRA -> ll_hr (CT 7)   DTS core -> ll_core (CT 4)
# 2026-11-28 console: MA -> IEC output "dts" bitstream (was "pcm 2D"); TrueHD -> "D1|ddg". AVR result: TBC by the user.
if [ "${USE_LL:-0}" = 1 ] && [ -z "${UB820_LLBIN:-}" ]; then
  # audio switching (2026-11-29): starting on a lossy track of a file that also has a lossless one -> the build of the
  # file's first lossless track. Live test (DTS core + AC-3): ll2_core labels both correctly after every switch (decoder-open
  # report: AC-3 -> 0, others -> P1); ll_all left DTS core as PCM (CT 2) after the switch; plain .lossless = PCM too.
  # Only when every lossy track is AC-3: an ll2 build labels any other codec (AAC, E-AC-3, MP3) with its P1 value at
  # decoder open; then ll_all (= .lossless + play-time table, same as plain .lossless for those codecs) is used.
  case "$AC:$ACODEC" in truehd:*|dts:*) LLF="$AC:$ACODEC";; *) LLF=""; [ "${NONAC3:-0}" = 0 ] && LLF="${LL1:-}";; esac
  case "$LLF" in truehd:*) LB=ll_thd;; dts:48) LB=ll_ma;; dts:46) LB=ll_hr;; dts:*) LB=ll_core;; *) LB=all;; esac
  # 2026-11-29: vcavsrv.ll_all = .lossless + play-time CT table @0x1db88 fixed (TrueHD 6, DTS 4, HRA 7, MA 8; no P1).
  # The old ll_* got overwritten to PCM by the per-event report (findings/hd-audio-output.md section 13/14). Atmos confirmed.
  # ll2_* = ll_all + P1 (decoder-open report = same CT), so HDMI switches when the decoder opens, not ~1 s into play.
  if [ -n "$LB" ] && [ -x $BIN/vcavsrv.ll2_${LB#ll_} ]; then LB=ll2_${LB#ll_}
  elif [ -n "$LB" ] && [ -x $BIN/vcavsrv.ll_all ]; then LB=ll_all; fi
  [ -n "$LB" ] && [ -x $BIN/vcavsrv.$LB ] && UB820_LLBIN=$BIN/vcavsrv.$LB && echo "ub820run: lossless: $UB820_LLBIN" >&2
fi
# ---- HD route BEGIN (2026-11-30, findings/hd-route.md) ----
# 4KOTT (--4k: SW_VIDEODL + play mode 8) tears the home UI down: at the use-case change gserver flips its buffers and
# subovl has to retake plane 7 (the flash burst at every film start, findings/stock-trace.md). The HD route (--hd:
# SW_DIVX + play mode 7 = the stock USB player's DIVX use case) keeps the home alive, and subovl owns plane 7 for the
# whole play (loading black, then the transparent LOSD0), so the 2026-11-28 problem (home redrawn over the video) is
# gone. On this route mocserver takes the audio coding and the HDMI video format from stream type 0x16 (STREAM_DIVX),
# while vcavsrv reports under 0x19 (VIDEODL): measured 2026-11-30, 24p films stayed at 4K50P and DTS-HD MA showed
# C:ddg/pcm. So the HD route runs a copy of the vcavsrv build it would use anyway with the stream type of its two
# AUDIO reports 0x19 -> 0x16 (movne.w r8 @0x15936 per DSP event, movne r7 @0x16626 at AVD open; /tmp/vcavsrv.hd,
# made per film below, every byte checked first), and ub820play reports its vf preset under 0x16 (UB820_VFTYPE).
# vcavsrv's VIDEO reports stay on 0x19 (ignored on this route): typed, its first-picture report of a 1920x1040 film
# ("fm12") switched 24p back to 4K50P (4KOTT does the same today). Result: 4K24P (also for 1040-line films),
# lossless/AC-3 bitstream and seeks as on 4KOTT, home never Final'd. UB820_HDTY_OFF = other file offsets (tests;
# all 9 report sites: 0x5802 0x5938 0x5b24 0x5d3c 0x6134 0x6626 0x6900 0x6b58 0x6c7a).
# HD: <= 1920x1088, SDR, not hardware MPEG-4 (DivX path untested on this route). 4KOTT: anything bigger, HDR
# (PQ / HLG / Dolby Vision; HEVC checked in its SPS), an unknown size or HEVC colour, hardware MPEG-4, or no typed
# vcavsrv possible.
# Overrides: UB820_ROUTE=hd|4k; /conf/ub820.no_hdroute or /tmp/ub820.no_hdroute (0-byte flags) = 4KOTT as before.
# HEVC: this ffmpeg has no HEVC decoder, so its stream line shows "none" and no colour info unless the container
# carries it (2001 and Backdraft are PQ and show nothing). 4KOTT signals HDR from vcavsrv's video reports (2001:
# "fm15 cm9 eotf16"), which the HD route does not use, so an HDR film must not take it. hevc_vui looks for the VUI
# colour description primaries 9 + transfer 16 (PQ) or 18 (HLG) + matrix 9 as a 24-bit pattern at any bit offset of
# the SPS (hvcC extradata or Annex-B; emulation-prevention bytes removed; up to the next start code or 1 KB).
# Prints sdr | PQ | HLG | "" (no SPS found = unknown = 4KOTT). Checked: 4 PQ files (2001, Akira, Apollo 13, Backdraft)
# and 7 SDR x265 files classified right.
hevc_vui(){ $FF -nostdin -loglevel error -i "$F" -map 0:v:0 -c copy -bsf:v dump_extra -frames:v 1 -f rawvideo - 2>/dev/null |
  $BB head -c 65536 | $BB hexdump -v -e '1/1 "%02x "' | $BB awk '
    BEGIN { split("0000 0001 0010 0011 0100 0101 0110 0111 1000 1001 1010 1011 1100 1101 1110 1111", q, " ") }
    { for (i = 1; i < NF && n < 3; i++) if ($i == "42" && $(i+1) == "01" && (($(i-1) == "01" && $(i-2) == "00" && $(i-3) == "00") || $(i-5) == "21" || $(i-5) == "a1")) {
        z = 0; s = ""
        for (j = i + 2; j <= NF && j < i + 1024; j++) {
          if (z >= 2 && $j == "01") break
          if (z >= 2 && $j == "03") z = 0
          else { if ($j == "00") z++; else z = 0; s = s $j }
        }
        bits = ""; for (k = 1; k <= length(s); k++) bits = bits q[index("0123456789abcdef", substr(s, k, 1))]
        n++
        if (bits ~ /000010010001000000001001/) p = "PQ"
        else if (bits ~ /000010010001001000001001/ && p == "") p = "HLG"
      } }
    END { if (n) print (p == "" ? "sdr" : p) }'; }
RTW=""
if [ -n "${UB820_ROUTE:-}" ]; then [ "$UB820_ROUTE" = hd ] && MODE=--hd || MODE=--4k; RTW="UB820_ROUTE=$UB820_ROUTE"
elif [ -f /conf/ub820.no_hdroute ] || [ -f /tmp/ub820.no_hdroute ]; then MODE=--4k; RTW="no_hdroute flag"
elif ! [ "${W:-0}" -gt 0 ] 2>/dev/null || ! [ "${H:-0}" -gt 0 ] 2>/dev/null || [ "$W" -gt 1920 ] || [ "$H" -gt 1088 ]; then
  MODE=--4k; RTW="${W:-?}x${H:-?}"
elif echo "$VL" | $BB grep -qE 'smpte2084|arib-std-b67' || echo "$INFO" | $BB grep -q 'DOVI'; then
  MODE=--4k; RTW="HDR (container)"
elif [ "$M4HW" = 1 ]; then MODE=--4k; RTW="hardware MPEG-4"
elif [ "$VC" = hevc ] && HVUI=$(hevc_vui) && [ "$HVUI" != sdr ]; then MODE=--4k; RTW="HEVC ${HVUI:-SPS not found}"
else MODE=--hd; RTW="${W}x${H} SDR"; fi
echo "ub820run: route ${MODE#--} ($RTW)" >&2
# typed copy of a vcavsrv build: $1 = source, writes /tmp/vcavsrv.hd; fails (rc 1) unless all 9 bytes are as expected
HDTY_OFF=${UB820_HDTY_OFF:-"0x5938 0x6626"}
hd_typed(){ [ -r "$1" ] || return 1; $BB cp "$1" /tmp/vcavsrv.hd.new 2>/dev/null || return 1
  for _o in $HDTY_OFF; do
    [ "$($BB dd if=/tmp/vcavsrv.hd.new bs=1 skip=$((_o)) count=1 2>/dev/null | $BB hexdump -v -e '1/1 "%02x"')" = 19 ] || { $BB rm -f /tmp/vcavsrv.hd.new; return 1; }
    printf '\026' | $BB dd of=/tmp/vcavsrv.hd.new bs=1 seek=$((_o)) conv=notrunc 2>/dev/null; done
  for _o in $HDTY_OFF; do
    [ "$($BB dd if=/tmp/vcavsrv.hd.new bs=1 skip=$((_o)) count=1 2>/dev/null | $BB hexdump -v -e '1/1 "%02x"')" = 16 ] || { $BB rm -f /tmp/vcavsrv.hd.new; return 1; }; done
  $BB chmod 755 /tmp/vcavsrv.hd.new && $BB mv -f /tmp/vcavsrv.hd.new /tmp/vcavsrv.hd; }
# ---- HD route END (part 1; part 2 at the vcavsrv bind mount) ----
# DivX agent: hardware MPEG-4: -fflags +genpts before -i; the decoder's codec info gets the real size and rate
if [ "$M4HW" = 1 ]; then DECOPT="$DECOPT $M4IN"
  case "$FPS" in 23.98) M4F=23.976;; 29.97|59.94|[0-9]*) M4F=$FPS;; *) M4F=25;; esac
  APL="$APL --size ${W:-1920}x${H:-1080} --fps $M4F"; fi
# ---- seek-polish BEGIN (2026-11-29 later): audio and video start together after a seek. With ffmpeg's default
# accurate seek, a TRANSCODED audio track (2001: AAC -> AC-3) is decoded and dropped up to the exact target while the
# copied video starts at the keyframe before it: the TS had audio 3.46 s after the video (device ffmpeg, 2001 at
# 1335 s) = picture first, sound ~3.5 s later. -noaccurate_seek starts both at the keyframe (0.34 s apart, the open-GOP
# leading pictures). Copied audio was already aligned (Oppenheimer: -0.06 s). UB820_ACCSEEK=1 = the old way.
NAS=""; [ "${UB820_ACCSEEK:-0}" != 1 ] && NAS="-noaccurate_seek"
# ---- seek-polish END ----
SSO=""; [ -n "$SS" ] && SSO="$NAS -ss $SS"
# Audio starting well before the first video frame (BHD: audio 0.000 s, video 1.364 s) made the decoder start its
# clock on the audio and freeze the picture ~1.2 s right after the start (2026-11-28). From the top, start at the
# first video packet instead. UB820_VSTART=0 turns it off.
if [ -z "$SS" ] && [ "$AT" != none ] && [ "${AN:-0}" -gt 0 ] && [ "${UB820_VSTART:-1}" != 0 ]; then
  VS=$($FF -nostdin -debug_ts -i "$F" -map 0:v:0 -map 0:a:$AT -c copy -frames:v 2 -f null - 2>&1 | $BB grep 'demuxer -> ' |
    $BB awk '/type:video/ && v==""{match($0,/pkt_pts_time:[-0-9.]+/); v=substr($0,RSTART+13,RLENGTH-13)}
             /type:audio/ && a==""{match($0,/pkt_pts_time:[-0-9.]+/); a=substr($0,RSTART+13,RLENGTH-13)}
             END{ if(v!="" && a!="" && v-a > 0.25) printf "%.3f", v }')
  [ -n "$VS" ] && { SSO="-ss $VS"; SS=$VS; echo "ub820run: audio starts before the video: starting at the first video frame (${VS}s)" >&2; }
fi
# Matroska keeps 1 ms timestamps (and the demuxer guesses DTS): 23.976p video then reaches the decoder with
# 41/42 ms jitter, seen as a stutter every few seconds on 4K HEVC (2026-11-28). A second, copy-only ffmpeg on the
# 90 kHz TS snaps PTS to the frame grid and rebuilds DTS as start + N frames. UB820_SNAP=0 turns it off.
SNAP=""; if echo "$INFO" | $BB grep -q '^Input #0, matroska' && [ "$VOPT" = "-c:v copy" ] && [ "${UB820_SNAP:-1}" != 0 ]; then
  case "$FPS" in 23.98|23.976) FS=1001/24000;; 24) FS=1/24;; 25) FS=1/25;; 29.97) FS=1001/30000;; 30) FS=1/30;;
                 50) FS=1/50;; 59.94) FS=1001/60000;; 60) FS=1/60;; *) FS="";; esac
  if [ -z "$FS" ]; then   # no usable frame rate in the header (e.g. "1k fps, 120 tbr"): measure 150 packets' PTS
    FS=$($FF -nostdin -debug_ts -i "$F" -map 0:v:0 -c copy -frames:v 150 -f null - 2>&1 | $BB grep 'demuxer -> .*type:video' |
      $BB sed -n 's/.* pkt_pts_time:\([0-9.]*\) .*/\1/p' | $BB sort -n | $BB awk '{p[NR]=$1} END{ if(NR<60) exit;
      d=(p[NR-10]-p[11])/(NR-21); n=split("1001/24000 1/24 1/25 1001/30000 1/30 1/50 1001/60000 1/60",c," ");
      be=1; for(i=1;i<=n;i++){ split(c[i],q,"/"); f=q[1]/q[2]; e=(d-f)/f; if(e<0)e=-e; if(e<be){be=e; bc=c[i]} } if(be<0.005) print bc }')
    [ -n "$FS" ] && echo "ub820run: matroska: measured frame period $FS s" >&2
    # 24p agent: the measured rate also drives the output clock / 24p choice below (header said e.g. "23.81 fps")
    case "$FS" in 1001/24000) FPS=23.976;; 1/24) FPS=24;; 1/25) FPS=25;; 1001/30000) FPS=29.97;; 1/30) FPS=30;;
                  1/50) FPS=50;; 1001/60000) FPS=59.94;; 1/60) FPS=60;; esac; fi
  if [ -n "$FS" ]; then
    # ffmpeg 7.1's matroska path gives B-frames DTS == PTS and its non-monotonic-DTS fix-up then mangles their PTS
    # (groups of frames 1 tick apart -> judder; 2026-11-28 capture). Rebuild DTS = first PTS + (N - 3) frames in the
    # demuxer's own (1 ms) time base: monotonic, <= PTS with 3 frames of reorder headroom; PTS left untouched.
    # Starting mid-file (-ss: resume, seek, session renewal) on an open-GOP stream: the frames after the keyframe can be
    # displayed up to ~5 frames BEFORE it, so N-3 puts their DTS after their PTS; ffmpeg 7.1 then "replaces by guess"
    # (PTS/DTS 1 tick apart for the rest of the run = uneven, slow-looking motion; 2001, 2026-11-29). N-8 is clean there.
    # ---- seek-polish BEGIN (2026-11-29, regression check): "pts=PTS" must be explicit. ffmpeg 7.1's setts sets
    # pts = its ts expression when no pts= is given, and the default ts is the INPUT DTS (libavcodec/bsf/setts.c:
    # VAR_TS = dts; new_pts = new_ts). So this filter replaced every PTS by the demuxer's guessed DTS = decode order:
    # all B-frame reordering lost. Oppenheimer (x264 1080p, B-pyramid) showed 18 pictures/s (every 4th frame
    # dropped) at 24p AND at 59.94 Hz, from the start and after seeks. Device TS check: PTS deltas in decode order
    # were all +1 frame before, +4/+2/+1/+3 (I P B b b) now. UB820_SETTSPTS=0 = the old string (A/B tests).
    # pts = max(PTS, new DTS): after a -ss start the open-GOP leading pictures (RASL, not decodable there) are shown
    # before the keyframe and would get PTS < DTS ("Invalid DTS ... replacing by guess" = 1-tick PTS groups); only
    # those few are clamped, every other PTS is the file's own. (The \, is a comma inside the -bsf list.)
    _X3="round((STARTPTS*TB+(N-3)*($FS))/TB)"; _XS="round((STARTPTS*TB+(N-${UB820_DTSK:-12})*($FS))/TB)"
    # DTS headroom after a -ss start: 2001 (HEVC open GOP) starts at a CRA with 7-8 leading pictures shown before it,
    # plus 2 frames of reordering, so a DTS of START + (N-8) frames is LATER than the PTS for most of the run (470 of
    # 693 frames had to be clamped = duplicate PTS = 21.6 pictures/s). Measured need: 9-10 frames (2001 at 1275/1335 s),
    # 2 (Oppenheimer). UB820_DTSK default is now 12 (set above).
    # UB820_SETTSPTS: 1 = the file's PTS, clamped to >= DTS (default); 2 = the same snapped to the frame grid;
    # 0 = the old string (PTS = the demuxer's guessed DTS).
    _G="round((STARTPTS*TB+round((PTS-STARTPTS)*TB/($FS))*($FS))/TB)"
    case "${UB820_SETTSPTS:-1}" in
      0) _P3=""; _PS="";;
      2) _P3="pts=max($_G\,$_X3):"; _PS="pts=max($_G\,$_XS):";;
      *) _P3="pts=max(PTS\,$_X3):"; _PS="pts=max(PTS\,$_XS):";;
    esac
    VOPT="-c:v copy -bsf:v 'setts=${_P3}dts=$_X3'"
    VOPTS="-c:v copy -bsf:v 'setts=${_PS}dts=$_XS'"
    # ---- seek-polish END ----
    echo "ub820run: matroska: rebuilding video DTS on the $FS s frame grid" >&2
    # (old experiment, UB820_SNAP=2: second copy-only ffmpeg snapping PTS too; it made things worse)
    if [ "${UB820_SNAP:-1}" = 2 ]; then SID="-streamid 0:4113"; i=0; while [ $i -lt "${AN:-0}" ] && [ "$AT" != none ]; do SID="$SID -streamid $((i+1)):$((4352+i))"; i=$((i+1)); done
      SNAP=" | $FFX -hide_banner -loglevel error -nostdin -i - -map 0 -c copy -bsf:v 'setts=pts=round(round(PTS*TB/($FS))*($FS)/TB):dts=round((round(STARTPTS*TB/($FS))+N-3)*($FS)/TB)' $SID -f mpegts -mpegts_flags +resend_headers -pcr_period 20 -"; fi
  fi
fi
# DivX agent: hardware MPEG-4 bitstream filters, in front of the matroska DTS rebuild when there is one (MKV MPEG-4
# with B-frames gets the same guessed, non-monotonic DTS as H.264 there)
if [ "$M4HW" = 1 ]; then M4B="mpeg4_unpack_bframes,dump_extra=freq=keyframe"
  case "$VOPT" in *"-bsf:v '"*) VOPT=$(echo "$VOPT" | $BB sed "s/-bsf:v '/-bsf:v '$M4B,/")
                                  [ -n "${VOPTS:-}" ] && VOPTS=$(echo "$VOPTS" | $BB sed "s/-bsf:v '/-bsf:v '$M4B,/");;
                  *) VOPT="-c:v copy -bsf:v $M4B";; esac; fi
# ---- subtitles BEGIN (subtitle switching, 2026-11-29: ub820sub.sh, subdump, subovl --src-file; player/subovl.md) ----
# Track list /tmp/ub820run.subtracks: embedded "N codec lang text|bitmap [title]" (N = ffmpeg 0:s:N; only codecs we can
# draw) + sidecar files next to the media "xK ext lang file PATH". The choice SUBSEL (none | N | xK) is applied by
# ub820sub.sh start (below, before the first session); the SUBTITLE key / web remote change it live (ub820sub.sh set).
SUBSEL=none; SUBON=""; SUBPID=""
echo "$INFO" | $BB awk '
  function out(){ if(on && kind != "") { lg = lang; if (lg == "") lg = "und"; tt = ""; if (title != "") tt = " " title; print n " " codec " " lg " " kind tt } on = 0 }
  /^ *Stream #/ { out() }
  /^ *Stream #.*Subtitle:/ { on = 1; l = $0; codec = l; sub(/.*Subtitle: /, "", codec); sub(/[ ,(].*/, "", codec)
    lang = ""; if (match(l, /\([a-z]+\): Subtitle:/)) { lang = substr(l, RSTART + 1); sub(/\).*/, "", lang) }
    kind = ""; if (codec ~ /^(subrip|srt|ass|ssa|mov_text|webvtt|text)$/) kind = "text"; else if (codec ~ /^(dvd_subtitle|hdmv_pgs_subtitle)$/) kind = "bitmap"
    title = ""; if (l ~ /\(forced\)/) title = "forced"; n = ns++; next }
  on && /^ +title +: / { t = $0; sub(/^ +title +: /, "", t); gsub(/[ \t]+$/, "", t); title = (title == "forced" ? t " (forced)" : t) }
  END { out() }' > /tmp/ub820run.subtracks
SD_DIR=${F%/*}; SD_B=${F##*/}; SD_B=${SD_B%.*}
$BB ls -1 "$SD_DIR" 2>/dev/null | $BB awk -v b="$SD_B" '
  { x = tolower($0); if (x !~ /\.(srt|vtt|ass|ssa)$/) next; all[++na] = $0; if (index($0, b) == 1) pre[++np] = $0 }
  END { if (np) for (i = 1; i <= np; i++) print pre[i]; else if (na <= 3) for (i = 1; i <= na; i++) print all[i] }' |
  while IFS= read -r SDF; do x=${SDF##*.}; r=${SDF%.*}; case "$r" in "$SD_B"*) r=${r#"$SD_B"};; esac
    r=$(printf '%s' "$r" | $BB sed 's/^[._ -]*//; s/ /_/g'); [ -n "$r" ] || r=und
    echo "x$($BB grep -c ' file ' /tmp/ub820run.subtracks) $(echo "$x" | $BB tr A-Z a-z) $r file $SD_DIR/$SDF" >> /tmp/ub820run.subtracks
  done
case "$ST" in
  none|"") ;;
  auto) SUBSEL=$($BB awk -v f="${F%.*}" '$4=="file"{ q=$0; for(i=1;i<=4;i++) sub(/^[^ ]* /,"",q); x=tolower(q); sub(/.*\./,"",x)
          if((x=="srt"||x=="vtt") && substr(q,1,length(q)-4)==f){print $1; exit} }' /tmp/ub820run.subtracks)
        [ -n "$SUBSEL" ] || SUBSEL=$($BB awk '$4=="text" && $3=="eng"{print $1; exit}' /tmp/ub820run.subtracks)
        [ -n "$SUBSEL" ] || SUBSEL=$($BB awk '$4=="text"{print $1; exit}' /tmp/ub820run.subtracks)
        [ -n "$SUBSEL" ] || { SUBSEL=none; echo "ub820run: subtitles auto: no sidecar file and no text subtitle stream" >&2; };;
  x[0-9]*|[0-9]*) if $BB awk -v n="$ST" '$1==n{f=1} END{exit !f}' /tmp/ub820run.subtracks; then SUBSEL=$ST
           else echo "ub820run: no subtitle track $ST we can show" >&2; fi;;
  *) if [ -r "$ST" ]; then SUBSEL=$ST; else echo "ub820run: subtitle file $ST not readable" >&2; fi;;
esac
if [ "$MODE" = --4k ] && [ "${UB820_SUBS_4K:-1}" = 0 ]; then SUBSEL=none; echo "ub820run: subtitles off on the 4K route (UB820_SUBS_4K=0)" >&2; fi
[ -x $BIN/ub820sub.sh ] || [ -r $BIN/ub820sub.sh ] || { [ "$SUBSEL" != none ] && echo "ub820run: $BIN/ub820sub.sh missing: no subtitles" >&2; SUBSEL=none; }
# subovl runs for the "Paused" / seek / track-switch OSD and the info panel (UB820_OSD=0: only while subtitle tracks exist)
SUBOSD=""; [ "${UB820_OSD:-1}" != 0 ] && SUBOSD=--osd
[ -x $BIN/subovl ] && { [ -n "$SUBOSD" ] || [ -s /tmp/ub820run.subtracks ]; } && SUBON=1
[ "$SUBSEL" != none ] && echo "ub820run: subtitles: $SUBSEL ($($BB awk -v n="$SUBSEL" '$1==n{print $2, $3; exit}' /tmp/ub820run.subtracks))" >&2
# ---- subtitles END ----
case "$VC" in hevc) VN=HEVC;; h264) VN=H.264;; mpeg2video) VN=MPEG-2;; mpeg1video) VN=MPEG-1;; vc1) VN=VC-1;; mpeg4) VN="MPEG-4 ASP";;
  *) VN=$(echo "$VC" | $BB tr a-z A-Z);; esac
VP=$(echo "$VL" | $BB sed -n 's/.*Video: [a-z0-9_]* (\([^)]*\)).*/\1/p'); [ -n "$VP" ] && VN="$VN $VP"
HDR=SDR; case "$VL" in *smpte2084*) HDR=HDR10;; *arib-std-b67*) HDR=HLG;; *", none,"*) HDR="";; esac   # none = pixel format unknown
echo "$INFO" | $BB grep -q 'DOVI' && HDR="Dolby Vision"; [ -n "$HDR" ] && HDR=" $(printf '\302\267') $HDR"
BR=$(echo "$INFO" | $BB sed -n 's/.*Duration:.*bitrate: \([0-9]*\) kb\/s.*/\1/p' | $BB head -1)
VX=""; [ "${VOPT#-c:v copy}" = "$VOPT" ] && VX=" $(printf '\302\273') converted to MPEG-2"   # $(printf): a %s argument keeps \ooo literal
SD="Subtitles: off"; [ "$SUBSEL" != none ] && SD="Subtitles: on"   # subovl shows the live /tmp/ub820sub.state instead
T0=${F##*/}; T0=${T0%.*}
printf '%s\nVideo: %s \302\267 %s \302\267 %s fps%s%s%s\n%s\n' "$T0" "$VN" "${RES%x*}$(printf '\303\227')${RES#*x}" "${FPS:-?}" "$HDR" \
  "$([ -n "$BR" ] && $BB awk -v b="$BR" 'BEGIN{printf " \302\267 %.1f Mbit/s", b/1000}')" "$VX" "$SD" > /tmp/ub820run.info
echo "ub820run: file=$F start=${SS:-0}s ui=${UB820_UI:-0}" >&2   # seek-polish: which film / position (log)
echo "ub820run: video=$VC ${W}x${H} -> $CODEC ($( [ "${VOPT#-c:v copy}" != "$VOPT" ] && echo copy || echo transcode)), audio[$AT]=${AC:-none} -> ${ACODEC:-none}, $MODE" >&2
# Pin the streaming ffmpeg to CPU 2 when video is copied (software video transcodes need all cores): with ffmpeg free to run on the cores
# vcavsrv's decoder threads use, live audio transcoding made the video stall ~0.3 s every ~5 s (2026-11-28; nice and
# SCHED_IDLE did not help, pinning did: 0 dips in 60 s). UB820_FFRUN overrides the runlow options ("" = no pinning).
FFR=${UB820_FFRUN-$( [ "${VOPT#-c:v copy}" != "$VOPT" ] && echo "-c 0x4")}   # transcode: all cores (pinned it fell behind)
[ -n "$FFR" ] && [ -x $BIN/runlow ] && FFX="$BIN/runlow $FFR $FF"
# ---- read-ahead buffer (2026-11-30, findings/readahead-buffer.md): ub820buf runs the streaming ffmpeg and keeps up to
# UB820_BUFMB (default 96; capped at MemAvailable - 128 MB) of its output in RAM, so ffmpeg reads ~10-20 s ahead of
# playback and Wi-Fi dips / the subtitle-extraction burst don't reach the decoder. Pass-through: no start or seek delay.
# The seek helper and the session restarts use the same $FFX. Off: UB820_BUFMB=0 or /conf/ub820.nobuf.
[ "${UB820_BUFMB:-96}" != 0 ] && [ -x $BIN/ub820buf ] && [ ! -f /conf/ub820.nobuf ] && FFX="$BIN/ub820buf ${UB820_BUFMB:-96} $FFX"
[ -n "$SSO" ] && [ -n "${VOPTS:-}" ] && VOPT0=$VOPTS || VOPT0=$VOPT
CMD="$FFX -hide_banner -loglevel error -nostdin $SSO $RAWIN $DECOPT ${UB820_FFIN:-} -i \"\$F\" -map 0:v:0 $VOPT0 $AOPT -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -pcr_period 20 -$SNAP"
[ -n "${UB820_TEE:-}" ] && CMD="$CMD | $BB head -c ${UB820_TEEMAX:-120000000} | $BB tee $UB820_TEE"   # test knob: capture what ub820play gets
if [ -n "${UB820_DRY:-}" ]; then echo "$CMD | $PL --codec $CODEC $MODE $APL -"
  echo "subtitles: $SUBSEL ($BIN/ub820sub.sh start); overlay: ${SUBON:+$BIN/subovl --src-file /tmp/ub820sub.src $SUBOSD ${UB820_SUBOPT:-} &}"; exit 0; fi
start_subs(){ [ -n "$SUBON" ] || return 0
  SR=""; [ -x $BIN/runlow ] && SR="$BIN/runlow -c 0x4"      # keep it off the decoder's CPUs (see the ffmpeg pinning)
  $SR $BIN/subovl --src-file /tmp/ub820sub.src $SUBOSD ${UB820_SUBOPT:-} >> /tmp/subovl.log 2>&1 < /dev/null & SUBPID=$!; }
stop_subs(){ [ -n "$SUBPID" ] || return 0; kill "$SUBPID" 2>/dev/null; wait "$SUBPID" 2>/dev/null; SUBPID=""; }
stop_extract(){ [ -r $BIN/ub820sub.sh ] && $BB sh $BIN/ub820sub.sh stop 2>> /tmp/subovl.log; return 0; }   # subtitle switching: extractor off
# ---- ub820keys BEGIN: remote-control daemon (IR/CEC/LAN keys -> ub820play ctl; findings/remote-keys.md) ----
# Runs for the whole playback (all renewal sessions); stopped before homerestore and on any exit. UB820_KEYS=0 = off.
KEYPID=""
start_keys(){ [ "${UB820_KEYS:-1}" != 0 ] && [ -x $BIN/ub820keys ] || return 0
  # HD route: the home is alive under the film, so OK / LEFT / RIGHT (pause, seek) must not also drive it (8 = the max)
  KBLK_HD=""; [ "$MODE" = --hd ] && KBLK_HD=",0x82,0x87,0x88"
  $BIN/ub820keys --log /tmp/ub820keys.log --sub-key ${UB820_SUBKEY:-0x150} --block 0xa,0x125,${UB820_SUBKEY:-0x150},0x85,0x86$KBLK_HD < /dev/null > /dev/null 2>&1 & KEYPID=$!; }   # subtitles key: POP-UP MENU (0x150) by default, the remote has no SUBTITLE key; UB820_SUBKEY=0x.. overrides (blocked from AM like PLAY/PLAYBACK INFO); UP/DOWN = subtitle delay +-0.25 s (2026-11-30), blocked too
stop_keys(){ [ -n "$KEYPID" ] || return 0; kill "$KEYPID" 2>/dev/null
  # 24p agent, 2026-11-29: bounded wait. A ub820keys that ignored SIGTERM kept this script in wait for good, so the
  # home and output-clock restore never ran (0x1b stayed NTSC at the home screen). 3 s, then SIGKILL.
  _i=0; while [ $_i -lt 15 ] && kill -0 "$KEYPID" 2>/dev/null; do $BB sleep 0.2; _i=$((_i+1)); done
  kill -0 "$KEYPID" 2>/dev/null && { kill -9 "$KEYPID" 2>/dev/null; echo "ub820run: ub820keys ignored SIGTERM: killed" >&2; }
  wait "$KEYPID" 2>/dev/null; KEYPID=""; }
# ---- ub820keys END ----
# output clock family restore (see "output clock" below): only on a real stop, never on a seek restart
restore_tvs(){ [ -f /tmp/ub820run.tvs ] && [ -x $BIN/mocset ] || return 0
  [ "${KEEP_TVS:-0}" = 1 ] || [ -f /tmp/ub820run.nohome ] && return 0
  v=$($BB cat /tmp/ub820run.tvs); $BB rm -f /tmp/ub820run.tvs
  case "$v" in 0|1|2) $BIN/mocset 0x1b=$v >/dev/null 2>&1; echo "ub820run: output clock restored (0x1b=$v)" >&2;; esac; }
# ---- resume points + next episode BEGIN (2026-11-29; native-access/player/resume.md) ----
# Only for plays started from a UI: media.cgi start_play, the admin panel and our own next-episode chain set UB820_UI=1
# (seek restarts keep the value via /tmp/ub820run.ui). Direct runs (test tools, other agents) never write /conf and
# never chain to another file.
#  * resume store /conf/ub820resume (jffs2, ~300 KB free): "id<TAB>pos<TAB>dur<TAB>path" per line, newest first, max
#    UB820_RESUME_MAX (4: the user wants only the 4 newest; older ones drop off); id = cksum of the path. Rewritten at most once per stop (rs_save), never during play,
#    skipped for seek restarts (marker /tmp/ub820run.seek from media.cgi) and when nothing changed. Watched past 95 %
#    or less than 60 s in -> the entry is dropped.
#  * next episode: the following video file in library order (ls -1F, like media.cgi), if the folder is under a TV
#    share or holds UB820_NEXT_MIN (3) video files, and is not a source root. /tmp/ub820run.next = its path (web
#    remote button). At a natural end (rc 0, no stop command, >= 90 % in) the overlay shows a countdown
#    (/tmp/ub820run.prompt, subovl --prompt); OK / timeout -> this script execs itself on the next file, RETURN /
#    STOP (ub820keys, web, panel write /tmp/ub820run.answer) -> normal stop. UB820_NEXT=0 = off, UB820_NEXT_WAIT=10 s.
RS_UI=${UB820_UI:-0}; RS_STORE=${UB820_RSF:-/conf/ub820resume}; RS_ARMED=""; RS_DONE=""; PRPID=""
echo "$RS_UI" > /tmp/ub820run.ui; : > /tmp/ub820run.next; $BB rm -f /tmp/ub820run.prompt /tmp/ub820run.answer
rs_save(){ [ -n "$RS_ARMED" ] && [ -z "$RS_DONE" ] || return 0; RS_DONE=1; [ "$RS_UI" = 1 ] || return 0
  [ -f /tmp/ub820run.seek ] && { $BB rm -f /tmp/ub820run.seek; return 0; }        # seek restart: the new run carries on
  [ /tmp/ub820play.status -nt /tmp/ub820run.base ] || return 0                     # no player status from this session
  _p=$($BB sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status); [ -n "$_p" ] || return 0
  case "$F" in *"	"*|*"
"*) return 0;; esac
  _b=$($BB cat /tmp/ub820run.base 2>/dev/null); [ -n "$_b" ] && BASE=$_b    # seek-polish: in-session seeks move it (also on a kill)
  _P=$($BB awk -v b="${BASE:-0}" -v p="$_p" 'BEGIN{printf "%d", b+p}'); _D=$($BB awk '{printf "%d", $1; exit}' /tmp/ub820run.dur 2>/dev/null)
  _K=$($BB awk -v p="$_P" -v d="${_D:-0}" 'BEGIN{print (p >= 60 && (d <= 0 || p < 0.95 * d)) ? 1 : 0}')
  # ---- seek-polish BEGIN (2026-11-29 night): a play that stops before 60 s keeps the earlier entry (user: Continue
  # Oppenheimer -> "Start from the beginning" -> 55 s -> HOME: the 2:36 entry was deleted). Only a film watched past
  # 95 % drops its entry now. ----
  if [ "$_K" = 0 ] && $BB awk -v p="$_P" -v d="${_D:-0}" 'BEGIN{exit !(p < 60 && (d <= 0 || p < 0.95 * d))}'; then
    echo "ub820run: stopped at ${_P}s (< 60 s): resume point left as it was" >&2; return 0; fi
  # ---- seek-polish END ----
  _I=$(printf '%s' "$F" | $BB cksum | $BB cut -d' ' -f1)
  _O=$($BB awk -F '\t' -v i="$_I" '$1 == i {print NR ":" $2; exit}' $RS_STORE 2>/dev/null)
  if [ "$_K" = 1 ]; then [ "$_O" = "1:$_P" ] && return 0; else [ -n "$_O" ] || return 0; fi   # nothing changes
  { [ "$_K" = 1 ] && printf '%s\t%s\t%s\t%s\n' "$_I" "$_P" "${_D:-0}" "$F"
    $BB awk -F '\t' -v i="$_I" 'NF >= 4 && $1 != i' $RS_STORE 2>/dev/null | $BB head -n $((${UB820_RESUME_MAX:-4} - 1)); } > /tmp/ub820resume.tmp
  if $BB cp /tmp/ub820resume.tmp $RS_STORE.new 2>/dev/null && $BB mv -f $RS_STORE.new $RS_STORE; then
    [ "$_K" = 1 ] && echo "ub820run: resume point saved at ${_P}s" >&2 || echo "ub820run: resume point dropped (${_P}s of ${_D:-?}s)" >&2
  else $BB rm -f $RS_STORE.new; echo "ub820run: resume point NOT saved (/conf full?)" >&2; fi
  $BB rm -f /tmp/ub820resume.tmp; }
rs_cleanup(){ [ -n "$PRPID" ] && { kill "$PRPID" 2>/dev/null; wait "$PRPID" 2>/dev/null; PRPID=""; }
  $BB rm -f /tmp/ub820run.prompt /tmp/ub820run.ui /tmp/ub820run.next; rs_save; }   # ui/next: no stale flag for later direct runs
if [ "$RS_UI" = 1 ] && [ "${UB820_NEXT:-1}" != 0 ]; then
  _d=${F%/*}; _b=${F##*/}; _t=0; case "$F" in /tmp/nas/TV/*|/tmp/nas/*/TV/*|/tmp/nas/tv/*|/tmp/nas/*/tv/*) _t=1;; esac
  $BB grep -q " $_d " /proc/mounts && _t=-1                                       # a source root: never chain
  [ "$_t" -ge 0 ] && $BB ls -1F "$_d" 2>/dev/null | $BB awk -v b="$_b" -v t="$_t" -v m="${UB820_NEXT_MIN:-3}" '
    /^[.@]/ || /\/$/ { next } { n = $0; sub(/[*|=@]$/, "", n); x = tolower(n); e = x; sub(/.*\./, "", e)
      if (e !~ /^(mkv|mp4|m4v|mov|m2ts|mts|ts|avi|wmv|asf|mpg|mpeg|vob|webm|flv|ogv|ogm|wtv|divx|3gp|m2v|h264|264|hevc|265)$/) next
      if (x ~ /(^|[^a-z])sample([^a-z]|$)/) next; v[++c] = n; if (n == b) me = c }
    END { if (me && me < c && (t == 1 || c >= m)) print v[me + 1] }' | { IFS= read -r _n && printf '%s/%s\n' "$_d" "$_n"; } > /tmp/ub820run.next
  [ -s /tmp/ub820run.next ] && echo "ub820run: next episode: $($BB cat /tmp/ub820run.next)" >&2
fi
# ---- resume points + next episode END (part 1; part 2 after the session loop) ----
cleanup(){ $BB rm -f /tmp/ub820run.seekcmd; rs_cleanup; stop_keys; stop_subs; stop_extract; [ -n "${VBIN:-}" ] && $BB umount -l "${VREAL:-/usr/local/bin/vcavsrv}" 2>/dev/null; restore_tvs; }   # ub820keys: +stop_keys
trap cleanup EXIT
trap 'exit 143' TERM INT HUP
# ---- native-player recovery BEGIN (findings/native-player-recovery.md) ----
# Panasonic's own media player (apl_medm -> fmpsrv + apl_meda_plynv + flcsrv) holds the decoder (/dev/dtv/tdav*0, rtsc
# ch/buf ports, AVD ch0) while its USB file list is up, even after STOP. Starting us then makes vcavsrv fail
# (vcav_tdav_open_av EBUSY, vcr_open_port, AVD_ERR_STATE, unmute probe), crash in teardown and leave /tmp/vcavsrv.alive:
# every later run then says "vcavsrv not reachable" (the next vcavsrv waits on that lock forever). Our homerestore also
# paints the home over the still-running media app, so it looks like Home but the decoder stays taken.
# Recovery, no reboot: (1) media app alive -> inject the HOME key into apl_mgr (keyinj 0x57 = the IR remote's HOME
# through AM's LAN-key path); AM closes the media app the stock way (AVD_Close, flcsrv term, home). (2) clear a stale
# /tmp/vcavsrv.alive (no multi-threaded vcavsrv alive); release + wait out any run stuck on it. Acts only when needed;
# skipped while ub820play runs. UB820_RECOVER=0 turns it off.
native_holders(){   # pids holding the TDAV / rtsc stream ports (vcavsrv excluded) + a running fmpsrv
  { $BB ls -l /proc/[0-9]*/fd 2>/dev/null | $BB awk '/^\/proc\/[0-9]+\/fd:$/{split($0,a,"/"); p=a[3]; next}
      / -> \/dev\/dtv\/tdav(video|audio)0$| -> \/dev\/dtvrec\/rtsc\/ch[0-9]+$/{print p}'; $BB pidof fmpsrv; } |
    $BB tr ' ' '\n' | $BB sort -u | while read -r p; do
      [ -n "$p" ] && [ -d /proc/$p ] && [ "$($BB cat /proc/$p/comm 2>/dev/null)" != vcavsrv ] && echo "$p"; done; }
vcav_servers(){ for p in $($BB pidof vcavsrv); do   # a real server has many threads, a lock waiter has 1 (unknown = server)
  T=$($BB awk '/^Threads:/{print $2}' /proc/$p/status 2>/dev/null); [ "${T:-2}" -gt 1 ] 2>/dev/null && echo "$p"; done; }
other_runs(){ for p in $($BB pgrep -f ub820run.sh); do [ "$p" = $$ ] && continue
  [ "$($BB awk '/^PPid:/{print $2}' /proc/$p/status 2>/dev/null)" = $$ ] || echo "$p"; done; }
if [ "${UB820_RECOVER:-1}" != 0 ] && ! $BB pidof ub820play >/dev/null; then
  NH=$(native_holders | $BB tr '\n' ' ')
  # Netflix (apl_netflix, thread GIBBON_MAIN) can sit in the background holding rtsc ch0 (seen after a BD session,
  # 2026-11-28). Stop it the way a phone would: DIAL DELETE on the player's own DIAL server, then wait for it to exit.
  if [ -n "$NH" ] && $BB pidof apl_netflix >/dev/null; then
    echo "ub820run: recovery: Netflix (background) holds the decoder: stopping it via DIAL" >&2
    printf 'DELETE /dial_srv/apps/Netflix/run HTTP/1.0\r\nHost: 127.0.0.1:60030\r\n\r\n' | $BB nc 127.0.0.1 60030 2>/dev/null | $BB head -1 >&2
    i=0; while [ $i -lt 20 ] && $BB pidof apl_netflix >/dev/null; do $BB sleep 0.5; i=$((i+1)); done
    NH=$(native_holders | $BB tr '\n' ' ')
  fi
  if [ -n "$NH" ]; then
    echo "ub820run: recovery: Panasonic media player holds the decoder (pids $NH): sending HOME to close it" >&2
    if [ -x $BIN/keyinj ]; then $BIN/keyinj 0x57 >&2; else echo "ub820run: recovery: $BIN/keyinj missing" >&2; fi
    i=0; while [ $i -lt 40 ] && [ -n "$(native_holders)" ]; do $BB sleep 0.5; i=$((i+1)); done
    NH=$(native_holders | $BB tr '\n' ' ')
    if [ -n "$NH" ]; then echo "ub820run: ERROR: recovery: decoder still held by pids $NH after 20 s; not starting" \
      "(leave the Panasonic player with HOME, then retry)" >&2; exit 20; fi
    echo "ub820run: recovery: media player closed after ~$((i/2)) s" >&2; $BB sleep 2   # AM finishes its home transition
  fi
  if [ -e /tmp/vcavsrv.alive ]; then
    # a vcavsrv finishing a normal teardown removes the lock itself: give it 5 s before judging the lock stale
    i=0; while [ $i -lt 10 ] && [ -e /tmp/vcavsrv.alive ] && $BB pidof vcavsrv >/dev/null; do $BB sleep 0.5; i=$((i+1)); done
    if [ -e /tmp/vcavsrv.alive ] && [ -z "$(vcav_servers)" ]; then
      echo "ub820run: recovery: removing stale /tmp/vcavsrv.alive (vcavsrv lock waiters: $($BB pidof vcavsrv))" >&2
      OR=$(other_runs); [ -n "$OR" ] && : > /tmp/ub820run.nohome   # a run stuck on the lock: no home restore when it unwinds
      $BB rm -f /tmp/vcavsrv.alive
      i=0; while [ $i -lt 20 ] && { $BB pidof vcavsrv >/dev/null || [ -n "$(other_runs)" ]; }; do $BB sleep 0.5; i=$((i+1)); done
      [ -n "$(other_runs)" ] && echo "ub820run: recovery: an earlier ub820run.sh is still running ($(other_runs))" >&2
    elif [ -e /tmp/vcavsrv.alive ]; then echo "ub820run: recovery: a vcavsrv is still running ($(vcav_servers)); left alone" >&2; fi
  fi
fi
# ---- native-player recovery END ----
# one overlay at a time: stop leftovers from an earlier run (SIGTERM; they clear LOSD0 on the way out)
if [ -n "$SUBON" ] && $BB pidof subovl >/dev/null; then $BB killall subovl 2>/dev/null
  for i in 1 2 3; do $BB pidof subovl >/dev/null || break; $BB sleep 1; done; fi
[ -n "$SUBON" ] && : > /tmp/subovl.log         # one log per run (tmpfs)
# subtitle switching: no stale source / message from an earlier run before the overlay starts
: > /tmp/ub820sub.src; $BB rm -f /tmp/ub820osd.msg
# HD mode: make the UI plane fully transparent so the video shows full screen (gserver restores it on the next redraw).
# Not when subovl runs: it takes plane 7 itself (loading black), flipclear before it was one more picture change.
[ "$MODE" = --hd ] && [ -z "$SUBON" ] && [ -x $BIN/flipclear ] && $BIN/flipclear >/dev/null 2>&1
# Session renewal: vcavsrv allows ~300 transfers per session (~1.26 GB with 4 MiB writes). ub820play stops cleanly at
# the limit with rc 12 and records its position; restart from there (a few seconds' gap, home routing restored between).
# Experimental lossless passthrough: bind-mount the patched vcavsrv for this playback only (RAM; undone on exit/reboot)
# Patched vcavsrv for this playback only (bind mount in RAM; undone on exit/reboot):
#  * lossless mode: vcavsrv.ll2_*/ll_all (real audio coding type; findings/hd-audio-output.md)
#  * otherwise: vcavsrv.v24 = stock + 4 bytes (video class table 0x1dc70: 1080p/2160p 23.976/24 -> class 8) so the
#    first-picture report keeps the film's real 24p VideoFormat code and mocserver outputs 2160p24 instead of 50p
#    (findings/video-24p.md). The ll builds carry the same 4 bytes. UB820_24P=0 = stock vcavsrv for non-lossless plays.
# ---- 24p output BEGIN (24p agent, 2026-11-29; findings/video-24p-fix.md) ----
# 23.976/24 fps films go out at 2160p23.976/24 (the TV's 24p mode) when two things hold:
#  1. vcavsrv reports the film's real 24p VideoFormat: vcavsrv.v24 (class table 0x1dc70 -> 8, plus 0x5b60 0x28->0x2a:
#     AVD size class 5, which every 1080p stream reports, takes the rate-based 1080p case), so mocserver
#     switches HDMI to 24p. Lossless mode uses vcavsrv.<ll build>.24p (the same build + these bytes);
#  2. libavd paces one picture per vsync. vcavsrv never sets libavd's "video out mode" (AVD_SetVideoOutModeSelect,
#     which apl_bdv sets for discs), so on a 24 Hz output libavd showed every picture for 2 vsyncs and dropped every
#     other one (12 pictures/s = the "slow motion"). vcavoutmode.so, LD_PRELOADed into ub820play and inherited by the
#     vcavsrv it spawns, sets it after AVD_Start/AVD_Play. Measured: 24.0 pictures/s, 1 frame per 41.7 ms vsync.
# UB820_24P=0 = off (stock vcavsrv, 59.94 Hz with 3:2 for these films, as before).
V24=0; case "$FPS" in 23.98|23.976|24) [ "${UB820_24P:-1}" != 0 ] && V24=1;; esac
PLPRE=""; [ "$V24" = 1 ] && [ -r $BIN/vcavoutmode.so ] && PLPRE="LD_PRELOAD=$BIN/vcavoutmode.so"
[ "$V24" = 1 ] && [ -z "$PLPRE" ] && { V24=0; echo "ub820run: $BIN/vcavoutmode.so missing: no 24p output" >&2; }
VBIN=""
if [ "${USE_LL:-0}" = 1 ]; then VBIN=${UB820_LLBIN:-$BIN/vcavsrv.lossless}
elif [ "$V24" = 1 ] && [ -x "${UB820_V24BIN:-$BIN/vcavsrv.v24}" ]; then VBIN=${UB820_V24BIN:-$BIN/vcavsrv.v24}; fi
# lossless mode: the ll builds lack the 24p bytes; vcavsrv.<ll build>.24p = the same build + the v24 bytes
[ "$V24" = 1 ] && [ "${USE_LL:-0}" = 1 ] && { if [ -x "$VBIN.24p" ]; then VBIN=$VBIN.24p; else V24=0; PLPRE=""; fi; }
[ "$V24" = 1 ] && [ -z "$VBIN" ] && { V24=0; PLPRE=""; }
# the shim reaches vcavsrv only when ub820play spawns it: with a vcavsrv server already up, 24p would be 12 pictures/s
[ "$V24" = 1 ] && [ -n "$(vcav_servers 2>/dev/null)" ] && { V24=0; PLPRE=""; VBIN=${VBIN%.24p}; [ "${USE_LL:-0}" = 1 ] || VBIN=""
  echo "ub820run: a vcavsrv is already running: 24p off for this play (59.94 Hz)" >&2; }
[ "$V24" = 1 ] && echo "ub820run: 24p output for ${FPS} fps (vcavsrv 24p report + libavd out mode)" >&2
# ---- vf-preset BEGIN (2026-11-30, findings/seek-polish.md §8): tell ub820play the film's MOC_VideoFormat so it can set
# the HDMI mode before PLAY (as apl_bdv does for discs). 24p films only (25/50 and 30/60 already switch before PLAY
# through the 0x1b clock family). Codes from vcavsrv's tables: 2160p 23.976 0xf / 24 0x10, 1080p 23.976 5 / 24 6.
# UB820_VFPRE=0 = off.
VFO=""; if [ "$V24" = 1 ] && [ "${UB820_VFPRE:-1}" != 0 ]; then
  case "$FPS" in 24) _r=24;; *) _r=23;; esac
  if [ "${W:-0}" -gt 1920 ] || [ "${H:-0}" -gt 1088 ]; then [ $_r = 24 ] && VFO="--vf 0x10" || VFO="--vf 0xf"
  else [ $_r = 24 ] && VFO="--vf 6" || VFO="--vf 5"; fi
  echo "ub820run: HDMI mode preset: $VFO" >&2
  # with the mode set ahead, the warm-up restart is only needed when the preset did not reach 4K24P
  [ -z "${UB820_WARMUP:-}" ] && export UB820_WARMUP=auto; fi
# ---- vf-preset END ----
# ---- 24p output END ----
[ "$M4HW" = 1 ] && VBIN=$BIN/vcavsrv.m4   # DivX agent: hardware MPEG-4 (stock + MPEG-4 patch; lossless is off for these plays)
# always drop a leftover bind mount first (a killed run skips cleanup; it would keep the old build for every later play)
# /usr/local/bin/vcavsrv is a link to /usr2/bin/vcavsrv: /proc/mounts shows the real path. -l: a vcavsrv still running
# from an older session keeps its copy; new execs get whatever is mounted now.
VREAL=$($BB readlink -f /usr/local/bin/vcavsrv); [ -n "$VREAL" ] || VREAL=/usr/local/bin/vcavsrv
while $BB grep -q " $VREAL " /proc/mounts; do $BB umount -l "$VREAL" 2>/dev/null || break; done
# ---- HD route (part 2): the typed copy of this play's vcavsrv (the build chosen above, else the stock one) ----
if [ "$MODE" = --hd ]; then
  # a vcavsrv server already up keeps its own (untyped) binary: the bind mount would not reach it
  if [ -n "$(vcav_servers 2>/dev/null)" ]; then MODE=--4k; echo "ub820run: HD route: a vcavsrv is already running: route 4k" >&2
  # 2026-11-30: a lossless build with the 24p bytes (vcavsrv.ll*.24p) under the DIVX report type gives sound but a
  # black picture (TV/test demo clips: ll2_thd.24p, ll2_ma.24p, ll_all.24p; v24 and ll2_core are fine on HD). The same
  # build on 4KOTT shows the picture, with lossless audio and 24p: route those films 4k. UB820_ROUTE=hd still forces HD.
  elif [ "${UB820_ROUTE:-}" != hd ] && case "${VBIN##*/}" in vcavsrv.ll*.24p) true;; *) false;; esac; then
    MODE=--4k; echo "ub820run: HD route: ${VBIN##*/} (lossless + 24p) shows no picture under the DIVX type: route 4k" >&2
  elif hd_typed "${VBIN:-$VREAL}"; then
    echo "ub820run: HD route: vcavsrv.hd = $($BB basename "${VBIN:-$VREAL}") with report type 0x16 (STREAM_DIVX)" >&2
    VBIN=/tmp/vcavsrv.hd; export UB820_VFTYPE=${UB820_VFTYPE:-0x16}
    # 2026-12-03: the (dec 0, 0x16) table's picture geometry is the idle 576x720 / 0x0 after a reboot, and the DIVX
    # use case then shows no picture at all (findings/hd-route-2026-12-01). ub820play reports the film's size there
    # after BindDecoder and puts the idle default back at the end. Verified on the TV: picture back on the HD route.
    export VMOCDIVXVID=${VMOCDIVXVID:-${W}x${H}}
    # ub820play's teardown "neutral VideoFormat" report goes to type 0x19 only, so the 0x16 table keeps the last HD
    # film's 24p format, and the next HD start re-applied it at vcavsrv's AVD open (seen 2026-11-30: 4K24P before the
    # preset, no settle wait). Neutral placeholder (3 = 1080) under 0x16 first; at the home screen this changes nothing.
    [ -x $BIN/mocreport ] && $BIN/mocreport 0 0x16 0x98=3 0x10=3 >/dev/null 2>&1
  else MODE=--4k; echo "ub820run: HD route: no typed vcavsrv possible (${VBIN:-$VREAL}): route 4k" >&2; fi
fi
if [ -n "$VBIN" ]; then
  $BB mount --bind "$VBIN" /usr/local/bin/vcavsrv
  echo "ub820run: vcavsrv = ${VBIN##*/} (bind mount)" >&2
fi
BASE=${SS:-0}; N=0
$BB rm -f /tmp/ub820run.nohome
# slow-input hint (ub820play slow_check, 2026-11-30): once per film -> clear its marker here (renewals and seeks keep
# it). A software video transcode is CPU-bound, so "Network too slow" would be wrong there: hint off.
# Test knob: UB820_FFIN = extra ffmpeg input options for the start and in-session seeks (e.g. "-readrate 0.7" = a slow input).
$BB rm -f /tmp/ub820run.slowwarn
$BB rm -f /tmp/ub820sub.delay      # subtitle delay nudge (UP/DOWN, ub820keys -> subovl): per film, kept over seeks
[ "${VOPT#-c:v copy}" = "$VOPT" ] && export UB820_SLOWMSG=""
printf '%s\n%s\n%s\n' "$F" "$AT" "$STARG" > /tmp/ub820run.cur
# duration (s) for the web remote's progress bar and seek clamp
echo "$INFO" | $BB sed -n 's/.*Duration: \([0-9]*\):\([0-9]*\):\([0-9.]*\),.*/\1 \2 \3/p' | $BB head -1 | $BB awk '{printf "%.1f\n", $1*3600+$2*60+$3}' > /tmp/ub820run.dur
# ---- output clock per film (2026-11-29, user-approved): mocserver's RAM-only 0x1b TV-system family (0 NTSC, 1 PAL),
# set through /tmp/mocset (which refuses any other attribute). 24/30/60-family films -> NTSC: 23.976 fps goes out at
# 59.94 Hz with an even 3:2 cadence (user: smoother than the uneven 24-on-50 hitch). 25/50 -> PAL. Panasonic's own
# USB player switches the same way. The original value is restored at the final stop, kept across seek restarts.
# UB820_60HZ=0 = leave the clock alone.
TVS=""; case "$FPS" in 23.98|23.976|24|29.97|30|59.94|60) TVS=0;; 25|50) TVS=1;; esac
# ---- seek-polish BEGIN: a film that goes out at 24p (V24=1) leaves the clock family alone. From a PAL home the NTSC
# switch was one extra HDMI re-sync (+2 s sleep) before the 24p one: 4 re-syncs at the start of 2001, now 3
# (findings/seek-polish.md). The family only matters if 24p fails (then 24-on-50 instead of 3:2 at 59.94).
# UB820_24P_NTSC=1 = switch to NTSC for 24p films as before.
[ "$V24" = 1 ] && [ "${UB820_24P_NTSC:-0}" = 0 ] && TVS=""
# ---- seek-polish END ----
if [ "${UB820_60HZ:-1}" != 0 ] && [ -n "$TVS" ] && [ -x $BIN/mocset ]; then
  CUR=$($BIN/mocset get 0x1b 2>/dev/null | $BB sed -n 's/.*0x1b=\(-\{0,1\}[0-9]*\).*/\1/p')
  if [ "$TVS" = 0 ] && [ ! -f /tmp/ub820run.tvs ] && [ -n "$CUR" ] && [ "$CUR" != 0 ]; then echo "$CUR" > /tmp/ub820run.tvs; fi
  if [ -n "$CUR" ] && [ "$CUR" != "$TVS" ]; then
    $BIN/mocset 0x1b=$TVS >/dev/null 2>&1
    echo "ub820run: output clock -> $([ "$TVS" = 0 ] && echo 'NTSC (59.94 Hz)' || echo 'PAL (50 Hz)') for ${FPS} fps" >&2
    $BB sleep 2                   # let HDMI re-sync before the player starts
  fi
  [ "$TVS" = 1 ] && $BB rm -f /tmp/ub820run.tvs
fi
# ---- front panel BEGIN: FIP shows PLAY / PAUSE + elapsed time like Panasonic's own player (findings/front-panel.md) ----
# fipset watch = 1 Hz updater: reads /tmp/ub820play.status + /tmp/ub820run.base and sets an ADS "NONDS" fip string
# (the same request ACE uses for "HOME"); hands the display back once the player is gone for 3 s and exits with this
# script (or on SIGTERM). Pinned to CPU 2. One updater at a time. UB820_FIP=0 = off.
if [ "${UB820_FIP:-1}" != 0 ] && [ -x $BIN/fipset ]; then
  $BB pkill -f "fipset watch" 2>/dev/null
  FR=""; [ -x $BIN/runlow ] && FR="$BIN/runlow -c 0x4"
  $FR $BIN/fipset watch --pid $$ < /dev/null > /dev/null 2>&1 &
fi
# ---- front panel END ----
# subtitle switching: start track (after ub820run.cur names this film; this shell owns the extractor)
[ -r $BIN/ub820sub.sh ] && $BB sh $BIN/ub820sub.sh start "$SUBSEL" "${SS:-0}" 2>> /tmp/subovl.log
start_keys                        # ub820keys: remote control on
RS_ARMED=1                        # resume points: any stop from here on records the position (rs_save)
while :; do
  echo "$BASE" > /tmp/ub820run.base
  start_subs                      # one overlay per player session: it exits/clears when this session's player is done
  # seek-polish: the in-session seek template (UB820_FASTSEEK=0 = off: seeks restart the whole session as before)
  if [ "${UB820_FASTSEEK:-1}" != 0 ]; then
    printf '%s\n%s\n%s\n%s\n' "$F" "$FFX -hide_banner -loglevel error -nostdin $NAS -ss @SS@ $RAWIN $DECOPT ${UB820_FFIN:-} -i \"\$F\" -map 0:v:0 ${VOPTS:-$VOPT} $AOPT -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -pcr_period 20 -$SNAP" "$$" "aswitch=${UB820_ASWITCH:-reopen}" > /tmp/ub820run.seekcmd
  fi
  # 2026-11-30: when the player is gone, end the read-ahead buffer(s) too. ub820buf exits by itself only when nobody
  # reads the pipe any more; a process still holding it (vcavsrv inherited it) kept this script waiting here for 15 min
  # after a HOME stop: no home screen (black), ub820keys still hooked. The pipeline's exit status stays the player's.
  eval "$CMD" | { $BB env $PLPRE $PL --codec $CODEC $MODE $APL $VFO ${UB820_PLAYOPT:-} -; _rc=$?   # 24p agent: $PLPRE (24p output block)
    for _p in $($BB pidof ub820buf); do kill "$_p" 2>/dev/null; done; exit $_rc; }
  RC=$?; N=$((N+1))
  # seek-polish: in-session seeks moved the film position: the base file is the truth now
  $BB rm -f /tmp/ub820run.seekcmd; _b=$($BB cat /tmp/ub820run.base 2>/dev/null); [ -n "$_b" ] && BASE=$_b
  _sp=$($BB cat /tmp/ub820run.seekpid 2>/dev/null); [ -n "$_sp" ] && kill "$_sp" 2>/dev/null; $BB rm -f /tmp/ub820run.seekpid
  stop_subs
  echo "ub820run: player exit $RC (session $N)" >&2
  # --- DivX agent block: the hardware MPEG-4 start failed before the first picture (rc 8 stale AVD, 9 PLAY, 11 no
  # picture) -> plain vcavsrv + the software MPEG-2 transcode from the same position (UB820_M4HW=0 skips hardware).
  if [ "$M4HW" = 1 ] && [ "$N" = 1 ] && { [ "$RC" = 8 ] || [ "$RC" = 9 ] || [ "$RC" = 11 ]; } &&
     ! $BB grep -q ' pos=[0-9.]*[1-9]' /tmp/ub820play.status 2>/dev/null; then
    echo "ub820run: hardware MPEG-4 failed (rc $RC): falling back to the MPEG-2 transcode" >&2
    M4HW=0; CODEC=mpeg2; VOPT=$M4SWVOPT; VOPTS=""; DECOPT=${DECOPT% $M4IN}; APL=${APL%% --size *}
    FFX=$FF; [ -n "${UB820_NICE:-}" ] && FFX="$BB nice -n $UB820_NICE $FF"   # transcode: all cores, no pinning
    while $BB grep -q " $VREAL " /proc/mounts; do $BB umount -l "$VREAL" 2>/dev/null || break; done; VBIN=""
    $BB sed -i "2s/\$/ $(printf '\302\273') converted to MPEG-2/" /tmp/ub820run.info 2>/dev/null
    CMD="$FFX -hide_banner -loglevel error -nostdin ${SSO} $RAWIN $DECOPT -i \"\$F\" -map 0:v:0 $VOPT $AOPT -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -pcr_period 20 -$SNAP"
    continue
  fi
  # --- end DivX agent block ---
  # seek-polish: rc 14 = an in-session seek failed after the old feed stopped: restart at the target (base file)
  if [ "$RC" = 14 ] && [ "$N" -lt 50 ]; then
    _p=$($BB sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status)   # a halt after the new picture: from there
    BASE=$($BB awk -v b="$BASE" -v p="${_p:-0}" 'BEGIN{printf "%.3f", b+p}')
    echo "ub820run: in-session seek failed: restarting the session at ${BASE}s" >&2
    _ap=$($BB sed -n 's/.* audio=\(0x[0-9a-f]*\)\/.*/\1/p' /tmp/ub820play.status)   # an audio switch by reopen: its track
    _tl=$($BB awk -v p="$_ap" '$2 == p {print; exit}' /tmp/ub820run.tracks 2>/dev/null)
    [ -n "$_tl" ] && { set -- $_tl; APL="--apid $2 --acodec $3$(echo "$APL" | $BB sed 's/^--apid [^ ]* --acodec [^ ]*//')"; AT=$1; }
    CMD="$FFX -hide_banner -loglevel error -nostdin $NAS -ss $BASE $RAWIN $DECOPT -i \"\$F\" -map 0:v:0 ${VOPTS:-$VOPT} $AOPT -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -pcr_period 20 -$SNAP"
    continue
  fi
  # ---- audio-fix BEGIN: rc 13 = an audio track switch failed and the switch back did too: never go home for that;
  # restart at the position on the track the player names (status audio=PID/codec), like a session renewal
  if [ "$RC" = 13 ] && [ "$N" -lt 50 ]; then
    _ap=$($BB sed -n 's/.* audio=\(0x[0-9a-f]*\)\/.*/\1/p' /tmp/ub820play.status)
    _tl=$($BB awk -v p="$_ap" '$2 == p {print; exit}' /tmp/ub820run.tracks 2>/dev/null)
    if [ -n "$_tl" ]; then set -- $_tl; APL="--apid $2 --acodec $3$(echo "$APL" | $BB sed 's/^--apid [^ ]* --acodec [^ ]*//')"; AT=$1
      $BB sed -i "2s/.*/$1/" /tmp/ub820run.cur 2>/dev/null
      echo "ub820run: audio switch failed: restarting on audio track $1 ($_ap)" >&2; RC=12
    else echo "ub820run: audio switch failed (rc 13), track ${_ap:-?} unknown: restarting on the start track" >&2; RC=12; fi
  fi
  # ---- audio-fix END ----
  [ "$RC" = 12 ] && [ "$N" -lt 50 ] || break
  POS=$($BB sed -n 's/.* pos=\([0-9.]*\).*/\1/p' /tmp/ub820play.status)
  [ -n "$POS" ] || break
  BASE=$($BB awk -v b="$BASE" -v p="$POS" 'BEGIN{printf "%.3f", b+p}')
  echo "ub820run: renewing session at ${BASE}s" >&2
  CMD="$FFX -hide_banner -loglevel error -nostdin $NAS -ss $BASE $RAWIN $DECOPT -i \"\$F\" -map 0:v:0 ${VOPTS:-$VOPT} $AOPT -f mpegts -mpegts_flags +resend_headers -streamid 0:4113 -pcr_period 20 -$SNAP"
  [ "$MODE" = --hd ] && [ -z "$SUBON" ] && [ -x $BIN/flipclear ] && $BIN/flipclear >/dev/null 2>&1
done
# ---- resume points + next episode BEGIN (part 2): record the position, then maybe chain to the next episode ----
rs_save
if [ "$RC" = 0 ] && [ "$RS_UI" = 1 ] && [ -s /tmp/ub820run.next ] && [ ! -f /tmp/ub820run.nohome ] &&
   ! $BB grep -q 'reason=stop-command' /tmp/ub820play.status 2>/dev/null &&
   $BB awk -v b="${BASE:-0}" -v d="$($BB cat /tmp/ub820run.dur 2>/dev/null)" '/ pos=/ { p = $0; sub(/.* pos=/, "", p); sub(/ .*/, "", p)
     exit !(d > 0 && b + p >= 0.9 * d) } END { if (!NR) exit 1 }' /tmp/ub820play.status; then
  NX=$($BB cat /tmp/ub820run.next); NN=${NX##*/}; NN=${NN%.*}; ANS=""
  # short name for the overlay: trailing "(576p ...)" / "[...]" groups dropped, max 48 characters
  NN=$(printf '%s' "$NN" | $BB sed 's/\( *[([][^][()]*[])]\)*$//' | $BB awk '{ if (length($0) > 48) $0 = substr($0, 1, 46) ".."; print }')
  if [ -r "$NX" ]; then
    echo "ub820run: end of file: next episode prompt (${UB820_NEXT_WAIT:-10} s): $NX" >&2
    $BB rm -f /tmp/ub820run.answer; i=$((${UB820_NEXT_WAIT:-10} * 2))
    printf 'Next: %s in %d s\nOK = play now, RETURN = stop\n' "$NN" $((i / 2)) > /tmp/ub820run.prompt
    if [ -x $BIN/subovl ]; then SR=""; [ -x $BIN/runlow ] && SR="$BIN/runlow -c 0x4"
      $SR $BIN/subovl --prompt /tmp/ub820run.prompt >> /tmp/subovl.log 2>&1 < /dev/null & PRPID=$!; fi
    while [ $i -gt 0 ]; do
      printf 'Next: %s in %d s\nOK = play now, RETURN = stop\n' "$NN" $(((i + 1) / 2)) > /tmp/ub820run.prompt.k && $BB mv -f /tmp/ub820run.prompt.k /tmp/ub820run.prompt
      $BB sleep 0.5; ANS=$($BB cat /tmp/ub820run.answer 2>/dev/null); [ -n "$ANS" ] && break; i=$((i - 1))
    done
    $BB rm -f /tmp/ub820run.prompt /tmp/ub820run.answer; [ -n "$PRPID" ] && { kill "$PRPID" 2>/dev/null; wait "$PRPID" 2>/dev/null; PRPID=""; }
    echo "ub820run: next episode prompt: ${ANS:-timeout}" >&2
    if [ "$ANS" != stop ]; then   # play it: same audio track / subtitle choice; no home restore, clock kept (as a seek)
      CA=$($BB sed -n 2p /tmp/ub820run.cur); CS=$($BB sed -n 3p /tmp/ub820run.cur)
      KEEP_TVS=1; cleanup; trap - EXIT TERM INT HUP
      exec $BB sh "$0" "$NX" "${CA:-0}" "" "${CS:-auto}"
    fi
  fi
fi
# ---- resume points + next episode END (part 2) ----
# 4K sessions tear the home UI down (4KOTT use case); bring it back: AM "go home" (42004) + ACEMGR ONPLAY.
stop_keys                         # ub820keys: remote control off before the home screen comes back
# (skipped when the web remote / ub820keys restarts us at once for a seek: /tmp/ub820run.nohome)
if [ -f /tmp/ub820run.nohome ]; then KEEP_TVS=1; $BB rm -f /tmp/ub820run.nohome
elif [ "$MODE" = --4k ] && [ -x $BIN/homerestore ]; then $BIN/homerestore >> /tmp/homerestore.log 2>&1; restore_tvs
else restore_tvs; fi
exit $RC
