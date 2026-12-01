# subovl: subtitle overlay for the native player

`subovl` draws text subtitles on top of `ub820play`'s video in **HD mode**.

- It renders SRT/WebVTT cues with stb_truetype into **LOSD0**. That is our own free 1920x1080 ARGB8888 OSD buffer: phys `0xE1FF0000`, bus `0x21FF0000`.
- It keeps UI plane 7 pointed at LOSD0, using the flipclear method.
- It times the cues from `ub820play`'s status file.

Status: in daily use on the device since 2026-11-28 (4K route, "Paused" OSD, seek flash, PLAYBACK INFO panel).
**2026-11-29: live track switching + bitmap subtitles (PGS / DVD)**, see the next section. The older sections below
describe the original text-only design; where they disagree, the 2026-11-29 section wins.

## Subtitle key and loading screen (2026-11-29, later the same day)

- **Subtitle key = POP-UP MENU (0x150).** The supplied remote has no SUBTITLE key. The launcher starts
  `ub820keys --sub-key 0x150` and blocks that key from apl_mgr while our player runs (`UB820_SUBKEY=0x..` overrides
  it). The "SUBTITLE key" below means this key; 0x34 was the first guess.
- **Loading screen.** While the player's status has `sync=1` (the silent warm-up session, see
  [`ub820play.md`](ub820play.md)) and until the real session's first *moving* picture, subovl shows "Loading..." and
  the title:
  - It fills the whole 1920x1080 LOSD0 buffer with opaque black (0xFF000000). The text tile is pre-composited onto
    black, so no translucent pixel lets the video through. UI plane 7 sits above the video, so the warm-up picture
    and the restart gap stay hidden.
  - Plane 7 is re-checked every ~10 ms while the black is up (1 s otherwise). An on-TV page that keeps repainting
    makes gserver point plane 7 back at its own buffers. The interval was 40 ms at first: all 14 re-points in one
    start were caught. 10 ms is under one refresh, so most stray frames are never scanned out.
  - At the first moving picture the buffer is cleared to transparent and the normal OSD comes back.
  - It is a pixel fill, not an AV mute, so HDMI is not touched.
  - Switches: `UB820_LOADING=0` (no loading text), `UB820_LOADING_BLACK=0` (text only, no black),
    `UB820_LOADING_HOLD=ms` (keep the text past the first picture; default 0).

## Track switching and bitmap subtitles (2026-11-29)

```text
 remote subtitle key ─ ub820keys ─┐                        ┌─ /tmp/ub820sub.src  (path of the current source, "" = off)
 web remote ?sub=ID ── media.cgi ─┼─ ub820sub.sh set ... ──┼─ /tmp/ub820sub.state (info-panel line)
 ub820run.sh (start, stop) ───────┘   (one implementation)  ├─ /tmp/ub820osd.msg   (4 s OSD feedback)
                                                            ├─ /tmp/ub820run.cur line 3 (choice survives seeks)
                                                            └─ subdump (extractor, CPU 2, nice 10) -> /tmp/ub820sub/<film>.<N>.srt|.bsub
 subovl --src-file /tmp/ub820sub.src  follows the pointer once a second; .bsub = bitmap cues, anything else = SRT/VTT
```

**Files** (new): `subdump.c` (+ `zlib/`, inflate only), `ub820sub.sh`; changed: `subovl.c`, `ub820keys.c`,
`ub820run.sh` (subtitle block), `media.cgi` (`?sub=`, buttons, seek keeps the choice).

### Track list and choice

- `ub820run.sh` writes `/tmp/ub820run.subtracks`:
  - embedded tracks we can draw: `N codec lang text|bitmap [title]` (`N` = ffmpeg `0:s:N`; text = subrip/ass/ssa/
    mov_text/webvtt, bitmap = `dvd_subtitle` and `hdmv_pgs_subtitle`; DVB subtitles are not listed);
  - sidecar files next to the media (`.srt .vtt .ass .ssa` whose name starts with the media name; if none, up to 3
    subtitle files of the folder): `xK ext label file PATH`.
- Arg 4 of `ub820run.sh` (media.cgi passes `auto`, or `/tmp/ub820run.cur` line 3 on a seek): `none`, `N`, `xK`, a path,
  or `auto` = same-name `.srt/.vtt` sidecar, else the first English text track, else the first text track. Bitmap tracks
  are never chosen automatically (switch to them with the key / web remote).
- The cycle order is off → embedded 1..n → sidecars → off. Labels: language name from the ISO 639-2 code + the track
  title when it is short (≤ 30 chars; longer ones are release names), e.g. `Subtitles: English (5/17)`; the info panel
  adds the kind: `· DVD bitmap`, `· Blu-ray PGS`, `· SRT text`, `· external srt`.

### ub820sub.sh

`start SEL POS` (ub820run.sh, before the first session; owner = the ub820run.sh pid) · `set SEL|next|prev` (key/web) ·
`stop` (ub820run.sh cleanup) · `list`. A `set` writes the choice, the info line and the OSD message at once and clears
the old track from the screen; the new track is applied 0.7 s later if no newer press came (cycling through 25 tracks
starts one extractor, not 25). Serialised with `flock /tmp/ub820sub.lock`.

Applying a track:
- sidecar `.srt/.vtt`: pointer = that file (subovl reads it directly);
- embedded track or `.ass` sidecar: `subdump` into `/tmp/ub820sub/<md5(file|size)>.<N>.srt|.bsub`. The cache of the
  current film is kept (other films' are deleted): a cache whose `.meta` says it covers the position is reused
  (`done=1`) or resumed with `--append` from its `upto`; otherwise a fresh extraction starts 10 s before the position.

### subdump (`subdump.c`, static musl, linked against the device FFmpeg's own `install/lib/*.a`)

- Opens the file, seeks to `--from`, demuxes, decodes the one subtitle stream with libavcodec (pgssub, dvdsub, subrip,
  ass, movtext, webvtt are in the build) and appends: text → SRT (ASS fields stripped to the text, override tags kept;
  invalid UTF-8 taken as Latin-1), bitmap → BSUB.
- Timestamps: film time = packet time − container `start_time` (same clock as `ub820run.base` + `pos`; m2ts files start
  at 600 s / 11.65 s). PGS events have no end (`UINT32_MAX`): an event lasts until the next one; an empty display set
  (0 rects) is written as a clear event. DVD events use the SPU stop time, else the packet duration, else the next event.
- **zlib**: the device FFmpeg has no zlib, so MKV tracks with zlib ContentEncoding (the DVD subtitle tracks of many MKV
  rips, e.g. *2001*) come through compressed ("Unsupported encoding type"). subdump inflates packets and codec private
  data (the idx palette) that start with a valid zlib header and inflate cleanly (zlib 1.3.1 sources, inflate only).
- **Pacing**: ≤ `--burst` (3) × real time and ≤ `--lead` (90) s ahead of the playhead (status `pos` + `ub820run.base`);
  it stops reading while paused once 90 s ahead. Measured unpaced on the NAS (Wi-Fi): ~22 MB/s (*2001* 9×, 1080p
  rips 100×+ real time), so the pacing, not the network, sets its load. Pinned to CPU 2 with nice 10 (`runlow -c 0x4 -n 10`).
- `OUT.meta`: `from= upto= done= kind= codec= w= h=`, rewritten about once a second.
- **Size cap**: Blu-ray PGS costs ~12 KB per cue (*Oppenheimer*: 1500 events = 18 MB for 37 min). Above `--capmb` (16)
  the BSUB is compacted to the cues from 60 s before the playhead on (written to `OUT.new`, renamed over `OUT`;
  subovl re-indexes on the inode change). Hard stop at `--maxmb` (64).
- Exits on SIGTERM, at EOF (`done=1`), or when the owner pid (ub820run.sh) is gone.

### BSUB format (written by subdump, read by subovl)

File header `"UBBSUB1\0"`, u32 version 1, u32 0. Then events, each a 32-byte header `u32 0x56455355, u32 len,
f64 t0, f64 t1 (<0 = open), u16 canvas_w, canvas_h, nrects, flags` followed by `nrects` × `{u16 x,y,w,h,npal,0;
u32 rlelen; u32 pal[npal] (0xAARRGGBB); rle}` (padded to 4). RLE per row: `c < 128` → `c+1` literal indices,
`c ≥ 128` → next byte repeated `c−126` times. One `write()` per event, so a reader sees whole events or a short tail.

### subovl changes

- `--src-file PATH`: the source is whatever path PATH holds; re-read when it changes (size/mtime), checked once a second.
  On a change the bottom cue is cleared at once. The positional file argument is now optional.
- `.bsub` sources: an index (t0, t1, offset) of the complete events is kept and extended once a second (a growing file
  is tailed; a smaller file or a new inode = start over). The event on screen at t is the last one starting at or before
  t, until its own end or the next event (an open last event is capped at 10 s).
- Scaling from the event canvas to 1920x1080 (DVD 720x576/480 → 2.67 × 1.875/2.25, PGS 1920x1080 1:1, UHD PGS
  3840x2160 → 0.5): premultiplied ARGB, separable bilinear for upscaling, box filter for downscaling. If the canvas is
  missing/too small it is guessed from the rects (≤ 720x576 → DVD, ≤ 1920x1080 → HD, else UHD).
- Slot overlap: a bitmap cue can sit at the top (PGS often places signs/top lines there) and slot_show zeroes its
  union box; the other slot is repainted whenever the boxes intersect (keeps "Paused", the panel and messages intact).
- OSD message: `/tmp/ub820osd.msg` is shown in the top slot for 4 s after it is written (with the time line under it
  while paused / after a seek). Writers: ub820keys (AUDIO), ub820sub.sh (SUBTITLE, web), media.cgi (`?sw=`).
- Subtitle delay nudge (2026-11-30): `/tmp/ub820sub.delay` = seconds (+ = later, max ±30), re-read whenever its mtime
  changes. ub820keys writes it (UP = +0.25 s, DOWN = −0.25 s, step `UB820_SUBSTEP` ms), and ub820run.sh clears it at
  each film start; it is kept over seeks. Shown as "Subtitle delay: +0.25 s (later)". Text and bitmap tracks.
- Known gap (2026-11-30): subovl is built without `-D_FILE_OFFSET_BITS=64`, so `stat()` on a sidecar `.srt` fails
  with EOVERFLOW on NFS exports with 64-bit inode numbers, and the sidecar never loads. Embedded tracks are not
  affected (they are extracted to /tmp). Fix: rebuild with `-D_FILE_OFFSET_BITS=64`.
- Skip-time display (2026-11-29, see [`docs/NATIVE-PLAYER-POLISH.md`](../../docs/NATIVE-PLAYER-POLISH.md)): `/tmp/ub820osd.seek` = `target dur dir`, written by ub820keys
  at every seek press (and by media.cgi `?seek=`), shows `» 1:07:33 / 2:28:49` with the bar at the target while it is
  < 6 s old and newer than this overlay. A new session with base > 1 s shows it from its start until the first picture
  (file < 30 s old); after a seek / resume start the position then stays up **8 s** (was 4).
- `--prompt FILE` (2026-11-29): player-less mode for the launcher's next-episode countdown. Shows FILE's text in the top
  slot while FILE exists (re-read every 100 ms), keeps plane 7 on LOSD0, exits 1 s after FILE is removed or on SIGTERM.
  Host test: `subovl.host --prompt FILE --render-at 0 --out x.raw`.
- Info panel: the audio line follows the player's live audio PID (`audio=0x110N` → track N), the subtitle line is
  `/tmp/ub820sub.state` when present.
- Host test: write synthetic BSUB events (format below) and run `subovl.host x.bsub --render-at T --out x.raw`.
- Clock hold: after an audio switch ub820play reports `pos=0` until the decoder shows a picture again (up to ~6 s);
  subovl keeps its extrapolated clock meanwhile (cues and the time line do not jump back to the session start).

### Verified on the device (2026-11-29; LOSD0 read back through /dev/exmem, logs)

- Alive (DVD subs 720x576, 14 tracks + 3 sidecar SRTs): start on track 4 (eng): cue drawn 1035x147 at (445,753),
  times match the extract (318.88-322.48 shown at t=318.92, cleared at 322.54). SUBTITLE key (keyinj 0x34) → ub820keys
  → `Subtitles: Track 6 (6/17)` OSD in the top slot, new extraction from the position. Three quick presses → one
  extractor (track 9, `Subtitles: Hungarian (9/17)`). Sidecar Danish SRT (900 cues, read directly). Back to track 4
  → cache resumed. Info panel: `Subtitles: Danish (15/17) · external srt` + `Audio 1/1 (eng): AAC stereo …`. Stop: no
  subdump / subovl left, cache kept.
- 2001 (zlib-compressed DVD subs 1920x1080 in a 22.6 GB 4K HEVC MKV): inflated, drawn with the idx palette
  (grey + black outline), from 1890 s; extractor 9× real time unpaced; stall measurement 0 dips / 28 s with subtitles,
  0 / 26 s without (`UB820_ELLOG` + `elan2.py`).
- Oppenheimer PGS 1080p, played live from 600 s with track 0: cues shown at their extract times (601.606 → shown at
  601.617, 604.234 → 604.281; left-aligned cues at 190,817/901). PAUSE with a cue on screen: "Paused 10:14 / 3:00:22" +
  bar at the top and the cue at the bottom both intact. RIGHT (remote seek +30 s through ub820keys → media.cgi): the run
  restarted with arg 4 = 0 (choice kept) and the seek flash "10:50 / 3:00:22" showed.
- Compaction: scratch extract with `--capmb 1` during that play: "compacted: 1423008 -> 310580 bytes, cues from 553.1 s",
  then appended on; the final file (105 events, 1.2 MB) parses end to end and renders. A BSUB renamed over the one a
  running subovl.host shows is re-indexed and the cue redrawn from the new file (slot key includes a file generation).
- Leon (15 SRT tracks) via the web remote: `auto` → English; `?sub=next` → `English - SDH (2/15)`; `?seek=30` restarted
  with arg 4 = 1 (choice kept) and resumed the extract (meta from=590 upto=754); `?sub=none`; `?stop=1` clean + home.
- CPU: subdump on CPU 2 at nice 10; `top` during a 2001 burst: 46 % idle, 19 % iowait; normal play ~85-93 % idle.

### To check on the TV (cannot be read back here)

1. DVD/PGS cue sharpness and colours (upscaled DVD bitmaps are bilinear: slightly soft); position inside the picture.
2. The 4 s OSD message and the info panel after switching; no flicker of the "Paused" label when a cue appears.
3. A PGS film with top-positioned signs (overlap repaint) - none found on the NAS yet.

**Files:**

| file | what |
|---|---|
| `subovl.c` | the daemon |
| `stb_truetype.h` | vendored v1.28 from nothings/stb, public domain / MIT |
| `subovl_font.h` | embedded fallback font, generated |
| `gen_subovl_font.c` | the host tool that generates it |
| `ub820run.subs.sh` | launcher with subtitles. A copy of `ub820run.sh`; the original is untouched. |
| `subovl-test/` | host harness, test SRT/VTT |

## Build

```text
zig cc -target arm-linux-gnueabihf.2.20 -O2 -s subovl.c -o subovl -ldl -lm     # device, ~115 KB
cc -DHOST -O2 subovl.c -o subovl.host -lm                                          # host test build
# only if the fallback font must change:
cc -O2 gen_subovl_font.c -o gen_subovl_font -lm && ./gen_subovl_font /usr/share/fonts/google-noto/NotoSans-Bold.ttf > subovl_font.h
```

The device binary imports only `GLIBC_2.4` and `GLIBC_2.17` functions (libc, libm, libdl). It has no `stdout`/`stderr` data symbols (checked with `readelf --dyn-syms`). All logging goes through `write(2)`.

## Usage

```text
subovl <file.srt|file.vtt> [--size PX] [--margin PX] [--status /tmp/ub820play.status]
       [--base-file /tmp/ub820run.base] [--offset SEC] [--font PATH|builtin] [--font-index N]
       [--width PCT] [--outline PX] [--shadow PX] [--color 0xRRGGBB] [--no-kern] [--verbose|-v]
```

| option | default | meaning |
|---|---|---|
| `--size` | 54 | font size in px per em. The line pitch is 1.22 × size. |
| `--margin` | 64 | Distance from the bottom edge. For `{\an7/8/9}` cues it is the distance from the top edge. |
| `--offset` | 0 | Seconds added to the media clock. A positive value shows subtitles **earlier**. |
| `--width` | 80 | Wrap width in % of 1920. |
| `--outline` / `--shadow` | 6 % / 4 % of size | Black outline radius / drop-shadow offset. |
| `--font` | see below | `builtin` forces the embedded font. |

Run it with the usual `LD_LIBRARY_PATH` (`…:/usr/dtvrec/lib:…`), because it dlopens `libavio.so`.

## How it works

### Plane 7 / AVIO

These rules follow the gotchas in LOG.md (2026-11-26).

- AVIO is **never held open.** At start, and then once a second, the daemon opens one short balanced window:
  1. `AVIO_UP_Open(0)`
  2. `_AVIO_UP_GFX_Get_Addr(7)`
  3. `AVIO_UP_GFX_Set_Addr(7, {1, 0x21FF0000, 0, 0}, 1)`, only if needed
  4. `AVIO_UP_Close()`

  A crash or `kill -9` can therefore leak an open only if it lands inside those few microseconds. If `Open` returns non-zero, the daemon makes no Get or Set call and skips that check.
- **flipclear's guard** decides whether to re-point:
  - plane 7 = `sel=1` and `0x21010000` or `0x217fc000` (gserver's LOSD1 buffers): re-point to LOSD0;
  - already `0x21FF0000`: nothing;
  - anything else: logged once and left alone.
- If gserver is not running (standby, UI stack torn down), subovl makes **no AVIO call at all** and exits.
- On exit (SIGTERM/INT/HUP, or the player is `state=done` for more than 2 s), it clears LOSD0 and **leaves plane 7 alone**. gserver re-flips plane 7 on its next draw.
- The re-point also undoes a gserver flip caused by a remote keypress during playback, within about 1 s.

### Drawing

- LOSD0 is mapped once from `/dev/exmem` (`O_SYNC`, `mmap64` at `0xE1FF0000`). It is fully cleared at start and at exit only.
- Each cue is composed off-screen into a tile:
  - fill coverage from stb_truetype, with subpixel x and kerning;
  - a soft disc dilation for the outline;
  - a shifted outline at 55 % for the shadow.
- The tile is then copied row by row (`memcpy`, as clockovl does) into its bounding box. A new cue rewrites the **union of the old and new boxes in one pass**: pixels outside the new box become 0. There is no blank frame and no full-buffer repaint.
- There are two slots: bottom, and top (`{\an7}`, `{\an8}`, `{\an9}`). Cues active at the same time are joined in start order.
- Text is centred, greedy word-wrapped to 80 %, and limited to 3 lines; extra lines are dropped and logged with `-v`. CJK text may break between any two ideographs.
- Pixel format is `0xAARRGGBB`, which is little-endian `bgra` in ffmpeg. clockovl's `EDGE 0xFF3A86FF` (blue) confirms the order.
- **Premultiplied alpha doesn't matter here.** The outline (radius ≥ 2) encloses the white fill's anti-aliased fringe, so every partial-alpha pixel is pure black: the host check counts 0 non-black partial pixels. Inside the outline alpha is 255, and the white-to-black blend is plain RGB.
- **Self-heal:** each 100 ms poll reads up to 6 opaque "sentinel" pixels of the current cue. If someone cleared LOSD0 (flipclear, for example), the cue is redrawn.
- Compose time on the host is 1–13 ms per cue, most of it the outline dilation. Expect roughly 10× that on the ARM (unmeasured). It is paid only when the cue changes.

### Fonts (first that works)

1. `--font PATH` (face `--font-index`, default 0).
2. `/tmp/NotoSansCJK-Regular.ttc` (face 0 = JP; CFF outlines; host-tested with the official static OTC).
3. `/tmp/subovl.ttf`, `/tmp/subovl.otf`.
4. A shallow scan (depth 2) of these directories for `.ttf`, `.otf` and `.ttc`, accepting only files with a valid magic:
   - `/tmp/fonts`
   - `/usr/local/share/fonts`
   - `/usr/share/fonts`
   - `/usr/local/font(s)`
   - `/usr/X11R6/lib/X11/fonts`
   - `/usr/lib/fonts`
   - `/usr/dtvrec/font(s)`

   None of these is known to hold a usable font on the UB820; nothing in the research notes names a device font path.
5. The embedded fallback: Noto Sans Bold (OFL), 40 px, 4 bpp, ASCII + Latin-1 + quotes, dashes, ellipsis, € and ♪. It is bilinear-scaled to `--size`. Other characters show as `?`.

stb_truetype does **not** read CFF2 or variable fonts. Fedora's `NotoSansCJK-VF.ttc` will not work, so use the static OTC. The font is `mmap`ed, so the 19 MB `.ttc` in tmpfs costs no extra RAM.

### Timing

- The status file is polled every 100 ms, re-opened each time because the player `rename()`s it. The base file is re-read on every poll.
- Media time = `base + pos + extrapolation + --offset`:
  - The anchor is reset whenever a *new* status write changes `pos` or the state. The anchor time is backdated by the file's age (mtime vs `CLOCK_REALTIME`, clamped to 0.5 s).
  - The extrapolation uses `CLOCK_MONOTONIC`, is capped at 1.5 s, and only applies in `playing` and `draining`. It is frozen in `*-paused`.
- Cues are shown only in `playing`, `draining` and their `-paused` forms, and only once `pos` has been seen. In `init`, `prebuffer`, `stopping` and `done` nothing is shown.
- There is no extrapolation while `pos` is still 0. The player reports 0 until the first picture, so this stops cues flashing early after a start or seek.
- **Stale files:** status writes older than subovl's own start are ignored. That covers the previous run's `state=done` and an rc=12 renewal's `done`. The done timer is armed only after a live state has been seen in this run. The watchdog's minimal `state=done rc=.. reason=..` line, which has no `pos`, is handled.
- Host timing test: cue on/off edges land 50–90 ms after the ideal time, which is the poll granularity.

### SRT / WebVTT parsing

- Any line containing `-->` starts a cue. Timestamps may be `H:MM:SS,mmm`, `MM:SS.mmm` or similar, and VTT cue settings are ignored. The text runs to the next blank line.
- Handled: BOM, CRLF, missing index lines, `WEBVTT`/`NOTE` blocks.
- Stripped: `<…>` tags, `{…}` ASS override blocks, `\N`, `\n` and `\h`.
- Decoded: `&amp; &lt; &gt; &quot; &apos; &nbsp;` and numeric `&#…;`.
- The file is re-parsed whenever its size or mtime changes, checked once a second, so a growing extract is picked up.

## Launcher: `ub820run.subs.sh`

```text
ub820run.subs.sh <file> [audio|none] [start_s] [sub: N|none|auto|/path/file.srt]
```

**Arg 4 defaults to `none`**, which behaves exactly like `ub820run.sh`.

`media.cgi` is not wired to this script yet:

- It launches `ub820run.sh` and passes only 3 args.
- Its `stop_play` finds the launcher with `pgrep -f 'ub820run.sh'`. That pattern does **not** match `ub820run.subs.sh`.

So, launched by hand, stop and seek from the web page work only because the launcher exits (and cleans up) once the player stops. To use subtitles from the web page, either:

- teach `media.cgi` to call `ub820run.subs.sh` with a 4th arg and widen its pgrep pattern (for example `ub820run`), or
- deploy this script under the old name once it is proven.

| arg 4 | what happens |
|---|---|
| `N` | Subtitle stream N, as ffmpeg's `0:s:N`, counting **all** subtitle streams. The list is in `/tmp/ub820run.subtracks` as `idx codec lang text\|bitmap`. |
| `N`, text codec (subrip/srt/ass/ssa/mov_text/webvtt/text) | Extracted in the **background**: `nice -n 10 $FF -nostdin -y -i file -map 0:s:N -flush_packets 1 -f srt /tmp/ub820.srt`. subovl picks cues up as the file grows. On a clean finish, `/tmp/ub820.srt.key` (file, track and size) is written so later runs and seeks reuse the file. An unfinished extract is killed on exit and leaves no key. |
| `N`, bitmap codec (hdmv_pgs_subtitle, dvd_subtitle, dvb_subtitle, …) | Logs `bitmap subtitles not supported yet` and plays without subtitles. |
| `auto` | Uses `<file>.srt` or `<file>.vtt` next to the media if present, else the first text stream. |
| `PATH` | Uses that `.srt` or `.vtt` directly. |

Other behaviour:

- **One `subovl` per player session**, inside the renewal loop:
  1. `$BIN/subovl <srt> $UB820_SUBOPT >> /tmp/subovl.log &` just before the player;
  2. `kill` (TERM) and `wait` right after it.

  Each rc=12 renewal starts a fresh daemon after the loop's `flipclear`. Leftover daemons from an earlier run get `killall` (TERM) first.
- **HD mode only.** In 4K mode the home UI is torn down and plane 7's state is unknown, so subtitles are skipped with a log line. `UB820_SUBS_4K=1` overrides this; it is untested, but the plane guard still applies.
- **Cleanup.** The lossless `trap … EXIT` is merged into `cleanup()`, which:
  - stops subovl,
  - stops or finalises the extract,
  - unmounts the patched vcavsrv if it was bound.

  `trap 'exit 143' TERM INT HUP` makes `kill` from `media.cgi` run the cleanup too.
- `/tmp/ub820run.cur` gains a 3rd line (the subtitle arg). `media.cgi` reads only lines 1–2.
- `UB820_DRY=1` also prints the extract and subovl commands.
- Host dry and fake runs worked: index, `auto`, missing index, unreadable file, cache reuse, and TERM cleanup.

## Host test harness

```text
poc/subovl-test/test_host.sh [static NotoSansCJK-Regular.ttc]     (OUT=dir to choose the output dir)
```

- Renders single cues into a 1920x1080 raw dump and converts them with `ffmpeg -f rawvideo -pix_fmt bgra -s 1920x1080 -i x.raw x.png`. It also writes `*_bg.png` (over a gradient, so the black outline is visible) and `*_bottom.png` (a 1:1 crop).
- Fonts covered: TTF (glyf), the CJK OTC (CFF), and the builtin font.
- Content covered: Latin-1, tags, top cues, wrapping, overlapping cues, VTT, and the 3-line cap.
- Checks that nothing outside the boxes is touched and that partial-alpha pixels are black.
- Runs a growing-SRT scenario: the file is missing at start and cues are appended, as background extraction produces them. It also clears the fake LOSD0 mid-cue to check that the sentinel redraw fires.
- Runs the daemon loop against a scripted status file. The fake LOSD0 is a file (`SUBOVL_FAKEFB`), and a fake libavio flips plane 7 back every N checks (`SUBOVL_FAKE_FLIP`). It covers:
  - stale done ignored,
  - `init`, `prebuffer`, `playing`,
  - base offset,
  - pause freeze, resume,
  - done → exit within about 2 s,
  - buffer cleared,
  - AVIO balanced.

## Known limits / to verify on the device

1. **Watch the once-a-second Open/Close pattern first.** It is a deliberate change from clockovl's proven pattern, which holds one open, and it is unproven on hardware. The log prints `plane check #N: AVIO_UP_Open=.. Get_Addr(7)=.. sel=.. addr=..` on the first check and on every change. Expect:
   - `Open=0` every time;
   - `addr=0x21ff0000 (LOSD0)` after the first re-point;
   - `exit (...): plane checks N, re-points M` at the end.

   Afterwards, confirm that gserver and the next playback still behave, since Opens are refcounted with a maximum of 7.
2. **First live run:** start `subovl -v` by hand over a playing HD video, after `flipclear`, and check that:
   - the text is visible;
   - the outline looks right (this also confirms the per-pixel alpha conclusion on real hardware);
   - the cue changes line up with speech.
3. **The static ffmpeg must have the `srt` muxer and the `subrip` encoder.** Check with `$FF -hide_banner -muxers | grep srt` and `-encoders | grep subrip`. Without them the extract fails, and `/tmp/ub820run.log` shows the ffmpeg error.
4. **Compose cost on ARM** is unmeasured. The `-v` log prints milliseconds per cue.
5. **Seeks and renewals restart at a keyframe.** With `-ss` and stream copy, `pos=0` is the keyframe *before* the seek point, so subtitles can be off by up to one GOP after a seek or renewal. `--offset` (via `UB820_SUBOPT`) is the manual workaround. A real fix would read the first PTS against the requested start.
6. **Extraction reads the whole file.** On a big MKV over USB the first run's cues trail the extractor. A start at minute 60 waits until the extractor reaches minute 60, and it competes with playback for I/O at nice 10. Later runs of the same file and track use the cache. Possible improvements:
   - a second `-ss <start> -copyts` extract for the first minutes;
   - extracting the sidecar on the host.
7. Plane 7 is re-pointed within about 1 s of a gserver flip, so a remote keypress flashes the home UI for up to a second. That is by design: the alternative is to leave the UI covering the video.
8. ASS styling, positioning (other than `\an7/8/9`), karaoke, and colours are dropped. RTL text and complex shaping (Arabic, Indic) are not shaped; stb_truetype does no shaping.
9. Bitmap subtitles (PGS, DVD, DVB) are out of scope. A later route is to decode them with ffmpeg to images and blit them into the same LOSD0 box.
