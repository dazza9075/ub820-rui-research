# Native player: seek, start, audio, 24p, front panel, resume, boot and home tile (2026-11-29)

Method notes for the second day of the native player ([NATIVE-PLAYER.md](NATIVE-PLAYER.md)). Sources are in
`examples/player/`. Method and tooling only: no Panasonic binaries, decrypted UI source, keys or device config.

Tags: **[C]** = measured on the device or read in code, **[I]** = inferred, **[PC]** = tested on the PC only.

> **Superseded in part (2026-11-29 evening to 2026-12-01).** The warm-up start (§3) is now a fallback only: the HDMI mode is
> set before PLAY, as the disc player does it, with a retry since 2026-12-01 ([HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md)
> §2). The boot loader (§12) now links the bundle from flash instead of copying it to RAM
> ([DIAGNOSTICS.md](DIAGNOSTICS.md) §1). The lossless switch is now automatic when the Setup says Bitstream.

Measuring tools used throughout:
* `mocpoll PERIOD_MS SECS attr...` (`mocpoll.c`, read-only). It polls mocserver's monitor attributes in one RPC session
  (fast enough for 40 ms) and prints a line on every change. Useful attributes: 0xef (HDMI video format: 65 = 4K60P,
  66 = 4K50P, 68 = 4K24P), 0x1b (clock family), 0x9e (audio coding type), 0x9f (channels), 0xa1 (1 = bitstream, 2 = PCM).
* `UB820_LOGTS=1` timestamps ub820play's log on the same clock, so HDMI changes and player events line up.
* A displayed-PTS sampler (reads libavd's "PTS on screen" field in vcavsrv every few ms through `/proc/PID/mem`)
  gives the real pictures per second and the frame step. That is the objective cadence measure used below.

## 1. In-session restart: seeks and audio switches without a new session [C]

**Before:** a seek stopped ub820play and vcavsrv, and the launcher started a new session at the target.
That cost ~20 s and 4 HDMI mode changes. An audio switch stopped and restarted only the audio on the running stream
(AUDIO STOP, new property, AUDIO PLAY). On a long-GOP 4K HEVC film that restart halted the decode about 10 s later.
It happened for AC-3 to AC-3 too, so the codec was not the cause.

**Now: ctl `reopen <fifo> <gen> [<apid> <acodec>]`.**
1. Stop the A/V decode and wait up to 1 s for in-flight transfers.
2. Reset the stream ring (STREAM ioctl 0xd608) and set the properties again.
3. Switch to the new input: a FIFO fed by a fresh `ffmpeg -ss` (the launcher keeps a template per session).
4. Prebuffer 2 MB plus up to 4 MiB / 1.5 s of read-ahead, then AUDIO PLAY and STREAM PLAY.

The vcavsrv session, the MOC route and the HDMI mode are all kept.
* Seek: **0 HDMI changes** (was 4). The picture is back **3.6-3.8 s** after the key press (was ~20 s).
* Audio switch = a reopen at the current position with a new audio PID. The picture is back ~2 s after PLAY.
  The soundbar format follows the track.
* The "new picture" detection re-reads the display clock after the ring reset. Comparing with the value from before
  the stop gave false 0-500 ms readings.
* **Guards.**
  * If a switch shows no picture within ~13 s, or halts within 45 s, the player goes back to the previous track
    with an OSD message. If that fails too, it exits rc 13 and the launcher restarts at the position.
  * If a reopen fails after the old feed has stopped, it exits rc 14 and the launcher does a classic restart at the
    target. A halt within 30 s of a reopen is rc 14, never "go home".
* Launcher side: `ub820run.sh --seek POS [PID CODEC]` and `--aswitch PID CODEC`. The web remote and the remote's
  keys both use them. `UB820_FASTSEEK=0` restores the classic seek.
* Limits: the reopen lands on the keyframe before the target, so up to one GOP is repeated. Video-only plays refuse
  the reopen and fall back to the classic seek.

## 2. Matroska PTS fix: `setts` without `pts=` overwrites PTS with DTS [C]

* **Symptom:** an H.264 MKV with a B-pyramid played at **18 pictures/s** at 24p and at 59.94 Hz alike: every 4th
  picture was dropped. It happened from the start and after seeks.
* **Cause.** The launcher rebuilds DTS for Matroska (ffmpeg 7.1 gives B-frames DTS == PTS) with
  `-bsf:v setts=dts=<expr>`. In ffmpeg 7.1's setts bsf, the default `ts` expression is the *input DTS*, and
  `new_pts = new_ts` when no `pts=` is given. So the rebuild replaced every PTS with decode order, and every B-frame
  lost its display time.
  * On the device's ffmpeg, the PTS deltas in decode order were +1 frame each (flat) instead of the file's
    +4/+2/+1/+3 pattern.
* **Fix:** `setts=pts=max(PTS\,<dts>):dts=<dts>`. The max() is a guard: a plain `pts=PTS` made ffmpeg "replace by
  guess" wherever PTS < DTS.
  * The DTS headroom after `-ss` went from 8 to 12 frames (`UB820_DTSK`).
  * An open-GOP HEVC film starts after `-ss` at a CRA with 7-8 leading pictures. With 8 frames of headroom, 470 of
    693 frames were clamped, which gave duplicate PTS and 21.6/s. With 12: 0 clamped, 24.0/s.
* After the fix: 24.0 pictures/s at the start, after an in-session seek and after an audio switch, for both test films.

## 3. Start: warm-up session hidden behind an opaque loading screen [C]

*Since 2026-11-29 (evening) this runs only when the HDMI preset did not reach 4K24P (`UB820_WARMUP=auto`). See
[HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md) §2.*

**Problem.** The session's first picture makes vcavsrv report the film's format, and mocserver switches HDMI
(e.g. 4K50P → 4K24P). The TV is then black for ~2 s while it locks. At a fresh vcavsrv, the first picture is also
already ~3 s into the stream, because the clock runs during the ~5 s decode start. The viewer first saw the film
at about 0:05.

Pausing on the first picture was tried first and dropped. PAUSE_OFF fails in that state, and the first picture is
~3 s in anyway.

**Warm-up start** (ub820play + `ub820run.sh --seek base`):
1. The first session starts **silent**: audio on an unused PID. The status carries `sync=1`.
2. Its first picture switches HDMI. A small child process watches 0xef through shared memory, because one MOC RPC
   can block for seconds while mocserver switches, which stalls the feed.
3. Once HDMI has been stable for `UB820_SYNCHOLD` − `UB820_SYNCEST` ms (5000 − 1000), the player asks the launcher
   for an in-session restart (§1) at the start position on the real audio track.
4. The decoder is warm: the picture comes back ~0.9 s later from the keyframe, with sound, and with no second HDMI
   change. `sync=1` clears at that picture.

**Hiding it:**
* **Opaque loading screen.** subovl's buffer (LOSD0) is shown on UI plane 7, which the mixer puts above the video.
  For the whole load (launch → warm-up → the real session's first moving picture), subovl fills the full 1920×1080
  buffer with opaque black. The "Loading..." tile is pre-composited onto black, so no translucent pixel shows the
  video. The buffer goes back to transparent at the first moving picture. This is a pixel fill, not an AV mute,
  so HDMI is untouched.
* **Plane-7 re-check.** When the player is launched from an on-TV page that keeps repainting, gserver keeps pointing
  plane 7 back at its own double buffers. The re-point was checked once a second; while the black is up it is now
  checked every **40 ms**. Later it went to 10 ms, which is under one refresh, so most stray frames are never scanned
  out. In one start, 14 re-points were all caught.
* **Video mute.** The warm-up session's video is also muted (VIDEO mute) right after its PLAY, and the restart
  unmutes it. In the short windows where gserver owns plane 7, there is only black video under it. VIDEO mute does
  not touch HDMI: the 24p switch still comes at the first picture.
* Cost: ~4.8 s more "Loading..." per film start. Switches: `UB820_WARMUP=0`, `UB820_WARMMUTE=0`,
  `UB820_LOADING_BLACK=0`.
* Remaining: short black flicks during the load, when gserver repaints on the ACE stage change and on each HDMI
  mode change. Removing them fully would need drawing above the UI plane or freezing gserver. Neither was done.

## 4. `-noaccurate_seek`: audio and video start at the same keyframe [C]

* With ffmpeg's default accurate seek, a **transcoded** audio track is decoded and trimmed to the exact target,
  while the **copied** video starts at the keyframe before it. On one film the first audio PTS was 3.46 s after the
  first video PTS: picture first, sound seconds later.
* The fix is `-noaccurate_seek` before every seek-type `-ss`: classic start at a position, renewal, rc 13/14
  restarts, and the in-session template. Both streams then start at the keyframe. Measured gap: 0.34 s, which is
  the open-GOP leading pictures. Copied audio was already aligned (-0.06 s).
* Side effect: the playhead lands up to one GOP before the target. `UB820_ACCSEEK=1` = the old behaviour.
* The software pulldown path (§11) instead uses `-copypriorss 0`, so copied audio is trimmed to SS like the decoded
  video.

## 5. HE-AAC → AC-3 [C]

Copied HE-AAC reaches the decoder as ADTS AAC-LC at half the rate with implicit SBR. It plays, but whether the SBR
half is decoded is unknown. The device's ffmpeg prints no AAC profile, so the launcher reads the first frame's
ADTS header itself:
* plain LC at the stream's rate is copied;
* anything else (HE-AAC, other object types) is transcoded to AC-3 2.0/5.1.

`UB820_AACCOPY=all` = the old rule (copy every AAC).

## 6. 24p output at 24 pictures/s [C]

* **Symptom:** 23.976 films at 2160p24 looked like slow motion. The sampler showed 12 pictures/s: two vsyncs per
  picture, and every other picture dropped.
* **Cause.** libavd keeps a per-channel "video out mode" and a select flag. The disc player calls
  `AVD_SetVideoOutModeSelect(h, 1)`; vcavsrv never does, so both stay 0.
* **Fix: `vcavoutmode.c`.** It is an LD_PRELOAD shim that wraps `AVD_Start` / `AVD_Play` and sets the select flag.
  It goes on ub820play's command line, and the vcavsrv that libvcavif fork+execs inherits it. With select on, libavd
  picks the mode from the content and output rates: one picture per vsync at 24 Hz, 3:2 at 59.94 Hz.
* The HDMI side, so that the film reports 24p and mocserver outputs 2160p24 (also for 1080p), is a small patch of
  your own vcavsrv copy (not in this repo).
* Measured: 24.0 pictures/s with 1-frame steps; every start, in-session seek and audio switch goes through the shim.
* 24p films no longer switch the clock family to NTSC, which saves one re-sync at the start
  (`UB820_24P_NTSC=1` = old). `UB820_24P=0` turns 24p off.

## 7. Lossless bitstream across seeks [C]

With the lossless vcavsrv build in use (opt-in flag file), a TrueHD clip kept 0x9e = 6 (TrueHD) and
0xa1 = 1 (bitstream) from the start, through an in-session seek, to the stop. 0xef stayed 4K24P. The reopen restarts
the A/V decode as one, without an audio-format change, so the soundbar has nothing to re-lock to. That is inferred
from the attributes; the time to sound was not checked by ear.

## 8. Front panel (FIP): PLAY / PAUSE and a running timecode [C]

* The front display is owned by Panasonic's display server (apl_dispsrv, "ADS"). Disc apps only report deck status,
  and ADS draws PLAY and the counter itself. Faking a deck status would mean making the media manager believe a
  drive is playing, which was rejected as unsafe.
* Apps that are not disc players use ADS's **"NONDS resource"** request, an EV message (c:62, f:67100
  create/update, f:67101 free). The home-screen manager puts `HOME` up this way.
* **`fipset.c`** sends the same request:
  * It borrows the current winning resource: it saves that payload, sends it back with only the text and mode
    changed, and restores it unchanged at the end. If nothing is up, it uses its own resource id. The oldest mode-1
    resource wins, so a new resource of our own would lose to HOME.
  * Mode `0x1041` gives the same record and indicator flags as ADS's own counter.
* `fipset watch` (1 Hz, pinned to CPU 2) reads the player status. It shows `PLAY` for 2 s, then the counter
  (`h:mm.ss`, base + pos). When paused, `PAUSE` and the counter alternate. It restores 3 s after the player is gone,
  and also on exit or SIGTERM.
* `fipset show` reads ADS's state read-only. `UB820_FIP=0` = off.
* Not checked by eye yet: whether the `:` / `.` segments look exactly like the disc counter's.

## 9. Subtitle key on POP-UP MENU (0x150) [C]

The supplied remote has no SUBTITLE key, and the LAN path does not forward SUB_TITLE either. The launcher therefore
starts `ub820keys --sub-key 0x150`: **POP-UP MENU** cycles the subtitles (off → tracks → sidecar files → off).
Like PLAY and PLAYBACK INFO, the key is in the block list, so apl_mgr's own handler never sees it during our
playback. Override it with `UB820_SUBKEY=0x..`.

## 10. Resume store [C]

* `ub820run.sh` keeps one line per film (`id<TAB>pos<TAB>dur<TAB>path`, newest first, id = `cksum` of the path) in a
  small file on `/conf`. It writes at most once per stop, never during play, and never for seek restarts.
* **At most 4 entries** (`UB820_RESUME_MAX`, default 4); older ones drop off.
* The position is the session's base (moved by every in-session seek and by the warm-up restart) + the player's
  `pos`, re-read at save time, so it stays absolute.
* **A play that stops before 60 s keeps the old entry unchanged.** "Start from the beginning", stopped early,
  used to delete it.
* **Past 95 %**, the entry is dropped.
* It is written to `/tmp` first, then copied + renamed. A full `/conf` leaves the old file intact and logs
  "NOT saved".
* Only UI launches (`UB820_UI=1`) use it. Test runs never write `/conf`.

## 11. Pulldown (telecined film in 29.97 fps rips): detection, off by default [PC]

* Some 29.97 fps rips are 23.976 film with every 5th picture a near-duplicate. At 59.94 Hz that gives a 2-2-2-4
  vsync cadence: a hitch ~6 times a second that reads as "low fps".
* The duplicates are fully coded B- **and** P-VOPs, so they cannot be dropped in the compressed domain.
* Fix: software decode → `fps=30000/1001,decimate` → 23.976 MPEG-2, which then takes the normal 23.976 route.
  * It needs an ffmpeg built with the `fps` and `decimate` filters.
* Detection: three parallel 4 s probes at 30/50/70 % of the film read decimate's per-cycle `maxbdiff` (debug log).
  * A cycle is "clean" when its lowest value is < 0.6× the next-lowest.
  * A window counts when ≥ 60 % of its cycles are clean and ≥ 85 % of those sit at one position.
  * Pulldown = 2 of 3 windows. The verdict is cached per file, so seeks don't probe again.
* `UB820_PULLDOWN`: 0 = off, 1 = detect, 2 = force. **Default off**, unless `/tmp/ub820.pulldown` exists.
* The detection was right on every test file and control tried: real pulldown, true 30p, 15→30 doubling, 25→29.97,
  23.976 and 25 fps controls. Output cadence and A/V sync were checked over a full film on the PC. Not run on the
  device yet.

## 12. Boot auto-load from a `/work` bundle (no flash) [C]

* `devdeploy.sh --persist` stores the verified files in `/work/ub820media/` (internal jffs2, survives reboots), with
  a `MANIFEST` of `md5  name` lines. Only changed files are copied (X.new + mv), each copy is verified, and the
  MANIFEST is swapped in last.
* One line in the existing `/conf/user-tweaks.sh` hook starts `ub820boot.sh` detached, but only if the flag
  `/conf/ub820media.autoload` exists. Recovery boots that skip user tweaks skip it too.
* `ub820boot.sh` is idempotent: a pid lock, flat names only, and it skips files that already match. Per MANIFEST
  line, it copies the file to `/tmp` and verifies the md5. **Since 2026-11-30 it verifies the file in `/work` and
  symlinks it into `/tmp` instead** (frees ~23 MB of RAM; `touch /conf/ub820media.copy` goes back to copies). Then it starts the LAN web remote, mounts the USB stick
  read-only (waits ≤ 60 s), waits for an IPv4 address (≤ 120 s) and mounts the NAS shares.
* Verified by a real reboot: 44 files, web remote, USB and 3 shares up 13 s after the loader started.
* Turn it off with `rm /conf/ub820media.autoload`.

## 13. Home-screen "Media" tile in place of Home Network [C]

The home carousel is data-driven, and its code is read-only bytecode. But it runs in the same JS context as the
`home.js` that the existing live-edit overlay already replaces ([HARDENING.md](HARDENING.md),
[ADMIN-PANEL.md](ADMIN-PANEL.md)). The method:
1. **Packages are globals, and `require` is a writable global.** The UI framework itself already replaces the global
   `require()` with a wrapper. Each loaded package then becomes a global of the same name.
2. Our `home.js` wraps `require()` once more. It always calls the real one first and returns its result. When the
   portal's item package (`pm_ex`) has loaded, it patches that object once (marked, so a reloaded package object is
   patched again).
3. It wraps **`pm_ex.getItemInfo(id)`**. For one slot id (the Home Network tile here) it returns its own
   `{title: "Media", icon: {normal, focus}, exec_func}`; every other id goes to the original. The carousel builder and
   the OK handler both go through `getItemInfo`, so the tile is drawn and launched with no other change.
4. `exec_func` opens the on-TV panel straight into its Media Library. The panel is a separate view and cannot see
   `home.js` globals, so a one-shot flag tells it. The flag is set through the panel's backend and expires after
   30 s.
5. The icons are two PNGs on `/conf`, reached with a `../` path out of the stock images folder. The stock user
   wallpaper uses the same kind of path.

* Every hook is in `try/catch` and falls back to the stock tile. A replaced tile was chosen because 7 tiles × 280 px
  would not fit in 1920 px.
* Mock-tested in Node first, then live after a reboot. Recovery: restore the previous `home.js` over SSH, then reboot.

## 14. `/conf` storage: never keep backups there [C]

* `/conf` is a ~1.5 MB jffs2 partition shared with the firmware's own config database. It survives flashes, which is
  why mods use it.
* jffs2 keeps erase blocks in reserve for garbage collection. Writes failed with **ENOSPC while `df` still showed
  ~240 KB free**, and even a 5-byte `cp` failed. Resume saves failed with it.
* The cause was ~110 KB of edit backups kept next to the live files.
* **Rule:** keep only live files on `/conf`, and keep backups off the player. Check real headroom
  with a test write, not with `df`. Write as X.new + rename, so a refused write never truncates the live file.
