# ub820play: native MPEG-TS player for the DP-UB820

`ub820play` plays a 188-byte MPEG transport stream from a file or a pipe on the UB820's own decoder. It talks to the stock `vcavsrv` decode server through `libvcavif` and routes the decoder to the screen through `libmoc`. It implements the recipe proven live on 2026-11-27 (Apollo 13 4K HDR played through):

- raw TS (stream type 0);
- 4 MiB writes;
- MOC routing;
- clean teardown with a home restore.

Window and OSD handling (flipwin, the alpha hole) is **not** done by the player. That is the launcher's job.

Source: `ub820play.c`. Background: [`docs/NATIVE-PLAYER.md`](../../docs/NATIVE-PLAYER.md) and
[`docs/NATIVE-PLAYER-POLISH.md`](../../docs/NATIVE-PLAYER-POLISH.md) (in-session seek, warm-up start, 24p, guards).

## Build

```text
zig cc -target arm-linux-gnueabihf.2.20 -O2 -s ub820play.c -o ub820play -ldl
```

- It builds without warnings, including with `-Wall -Wextra`.
- The binary imports only GLIBC ≤ 2.17 symbols and uses no stdio: all logging is `write(2)`.
- Run it with the usual library path:
  `LD_LIBRARY_PATH=/usr_root/lib:/lib:/usr/lib:/usr/dtvrec/lib:/usr/local/lib`.

## Usage

```text
ub820play [options] <file.ts | ->          (- = stdin)
```

| option | default | meaning |
|---|---|---|
| `--codec mpeg2\|h264\|vc1\|hevc\|vp9` | from the PMT | VIDEO property +0x11 (0 / 2 / 3 / 4 / 5). VP9 has no TS stream_type, so it must be given explicitly. |
| `--4k` | | 4KOTT routing: SW_VIDEODL (0x13) + play mode 8. Required for UHD. **The home UI is torn down** (see Known limits). |
| `--hd` | yes | DIVX routing: SW_DIVX (0x12) + play mode 7. For ≤ 1080p SDR. The home survives under the video. Since 2026-11-30 the launcher picks this route per file (see [docs/HD-ROUTE-AND-24P.md](../../docs/HD-ROUTE-AND-24P.md)). |
| `--vf CODE` | off | HDMI mode preset (2026-11-29 evening). After the open-time placeholder report and before PLAY, report the film's MOC VideoFormat (`0x98`/`0x10` = CODE) and wait for HDMI 0xef to settle, then `UB820_VFSETTLE` ms more. Since 2026-12-01: if HDMI has not switched after `UB820_VFRETRY` ms (7000), the format is reported once more, and the wait is capped at `UB820_VFWAIT` ms (14000). No wait when the output is already 4K24P. At teardown the neutral placeholder is reported back. |
| `--jukebox` | | audio-only mode: raw s16le stereo PCM through libavd's jukebox, no video and no vcavsrv (see [Jukebox mode](#jukebox-mode-audio-only-2026-11-30)) |
| `--vpid PID` | PMT, else 0x1011 | video PID that TDAV filters (VIDEO property +0x02) |
| `--pcrpid PID` | PMT, else 0x1011 | PCR PID. Used for pacing, and written to VIDEO +0x06 / AUDIO +0x0e (the server ignores both). |
| `--apid PID\|none` | first playable PMT audio track | Audio PID. `none` = video-only: the proven start (VIDEO property 5). |
| `--acodec aac\|ac3\|eac3\|mpeg\|heaac\|N` | from the PMT | vcav audio codec (AUDIO property +0x02): aac 0, ac3 1, mpeg 2, heaac 7, eac3 8 |
| `--afs HZ` | 48000 | AUDIO property +0x1c |
| `--lead SECONDS` | 3 | PCR lead kept ahead of the display clock |
| `--ctl PATH` | `/tmp/ub820play.ctl` | control FIFO (`""` = off) |
| `--status PATH` | `/tmp/ub820play.status` | status file (`""` = off) |
| `--block BYTES` | 4194280 | bytes per write, 96256 … 4194280 (rounded to whole packets) |
| `--max-writes N` | unlimited | writes per vcavsrv session. The old 300-transfer limit came from unread server events, which the player now drains; `UB820_DRAIN=0` brings back the 300 limit for tests. |
| `--max-inflight N` | 1 | write only while the FeedDecs in flight are ≤ N (0 … 2). The default is clamped so that the in-flight blocks fit the ~9 MiB ring. An explicit value is used as given (2 = the server's own gate). The value in effect is logged. |
| `--watchdog SECONDS` | 20 | kill the player and restore the home routing if the main loop is wedged (0 = off) |
| `--size WxH`, `--fps F` | 1920x1080, 24 | VIDEO property +0x18/+0x1c/+0x28. Only the size class (SD / ≤720 / above) and rate > 50 fps matter to `do_avd_start`. These are the skeleton's proven values; their effect in TS mode is unverified. |
| `--quiet`, `-v` | | warnings and errors only; or debug output (every ioctl, every write) |

### Environment (debug overrides, the same names as player_skeleton)

| env | meaning |
|---|---|
| `VMOCAVDEV=0x12..0x17` | override the widget device |
| `VMOCPLAYMODE=N` | override the play mode set before routing |
| `VMOC=0` | skip MOC routing: the decoder runs, but no picture is visible |
| `VMOCHOMEOSD=0` | skip the home OSD preset in the restore |
| `VPOOLCHK=0` | do not query the ACE memory pool (`/dev/fb6`) |
| `UB820_LOGTS=1` | prefix each log line with `[wall ms % 1e8]`, the same clock as `mocpoll` |
| `UB820_WARMUP=0\|auto`, `UB820_SYNCHOLD`, `UB820_SYNCEST`, `UB820_WARMMUTE=0` | warm-up start: off or `auto` (only when the `--vf` preset did not reach 4K24P; what the launcher sets since 2026-11-29 evening) / HDMI-stable hold (5000 ms) / restart-to-picture estimate (1000 ms) / no video mute |
| `UB820_VFTYPE` | stream type of the `--vf` report (default 0x19; the HD route uses 0x16, the DIVX attribute table) |
| `UB820_VFWAIT`, `UB820_VFRETRY`, `UB820_VFSETTLE` | `--vf` timing: total wait for the HDMI switch (14000 ms), re-report after (7000 ms), extra settle after the switch (2500 ms) |
| `UB820_SLOWMSG`, `UB820_SLOWSECS`, `UB820_SLOWMARK` | slow-input hint (2026-11-30). When the lead stays below 0.5 s for 8 s in a row while the block is still filling from the input, with at least 2 early partial writes, and not within 15 s of PLAY, a reopen or an audio switch, the player writes the text (default "Network too slow for this file"; `""` = off) to the OSD message file once. The marker file (default `/tmp/ub820run.slowwarn`) keeps it to once per film across sessions. The launcher clears it at each film start and turns the hint off for software video transcodes. |
| `UB820_ASWGUARD` | audio-switch guard window in s (45) |
| `UB820_REOPEN_PREREAD` | read-ahead in MiB before PLAY after a `reopen` (4; capped at 1.5 s) |

## Launcher example

```text
ffmpeg -i file.mkv -map 0:v:0 -map 0:a:0 -c copy -f mpegts -streamid 0:4113 -streamid 1:4352 -pcr_period 20 - \
  | ub820play --codec hevc --4k -
```

- This gives video on 0x1011 (with PCR) and audio on 0x1100.
- **Audio is only played for AC-3, E-AC-3, AAC and MPEG audio** with a stock vcavsrv. DTS, DTS-HD, TrueHD and LPCM cannot be reached through it, so the player warns and plays video only. (Since 2026-11-28 the launcher binds patched vcavsrv copies for lossless bitstream; see [docs/NATIVE-PLAYER.md](../../docs/NATIVE-PLAYER.md).) To keep the sound, transcode it: `-c:a eac3 -b:a 640k` (or `-c:a ac3 -b:a 640k`).
- **The A/V mode has been verified live since 2026-11-28.** If a run with audio still shows no picture or stalls, `--apid none` falls back to the video-only path.
- Extra tracks for switching: `-map 0:a:1 -streamid 2:4353` (0x1101), and so on.
- Add `-mpegts_flags +resend_headers` if the stream may be joined mid-way.
- A ≤ 1080p SDR file uses `--hd` (the default). The 2026-11-28 launcher used an alpha-hole window for it; since 2026-11-30 subovl owns plane 7 during play instead (see [docs/HD-ROUTE-AND-24P.md](../../docs/HD-ROUTE-AND-24P.md)).
- Wrap the launcher around this: flipwin before and after (gwin re-points plane 7 about 3 s after the use-case change), then wait for the player to exit.
- Before starting, if no vcavsrv is running, remove a stale `/tmp/vcavsrv.alive` (as `vtest.sh` does). A crashed vcavsrv leaves it behind, and the next one then waits for ever.

## Behaviour

1. **Input.** The player reads the file or stdin with `pselect()` + `read()`, so short reads, slow pipes and EOF are handled. It packs whole 188-byte packets into the write block.
   - A lost `0x47` sync byte triggers a resync: the player skips bytes until two sync bytes 188 apart.
   - The skipped byte count is logged.
   - 192-byte M2TS input is rejected with a hint. A trailing partial packet is dropped.
2. **Prebuffer.** Up to 2 MiB (or the whole input, if it is smaller) is read **before the device is touched**.
   - PAT/PMT in that window supply the codec, the PIDs and the audio track list.
   - Bad input therefore never routes the monitor.
   - The prebuffer goes out in one write (≤ 2 MB, because the type-0 ring takes only a few MB before PLAY). Then PLAY is sent. Tiny inputs are played after EOF.
3. **Session open.** The steps are:
   1. watchdog fork;
   2. `dlopen` libpthread (preload), libvcavif, libmoc/librpc;
   3. MOC route;
   4. `VcAvConnect` (or `VcAvCreate` + connect);
   5. open video0→video1 (wait AVAILABLE, STOP), stream0→stream1 (+ reset), audio0→audio1;
   6. STREAM property type 0;
   7. VIDEO property (type 5 for video-only, 2 for A/V; the PIDs; the codec);
   8. AUDIO property (A/V only);
   9. the **unmute health probe**. If it fails, vcavsrv has no AVD channel (stale state after an earlier vcavsrv crash) and the player exits with rc 8. **Reboot** before the next run.
4. **Start.** Video unmute → VIDEO PLAY → [AUDIO unmute → AUDIO PLAY] → STREAM_IOCPLAY → video unmute.
5. **PCR pacing.**
   - The player tracks the last PCR written, in 45 kHz units (base/2 = 27 MHz/600).
   - It polls `elapsed` (`0x4004d610`, the display PTS) every 50 ms.
   - It writes the next block only while `pcr_written − elapsed < lead`. Before the first picture the reference is the first PCR.
   - Blocks are 4 MiB. When pacing says wait, the player waits; it does not write small pieces. The only exception is an input so slow that the lead drops below about 1 s: then a partial block of ≥ 1 MiB (or anything, below 0.25 s) goes out early.
   - Every write also needs `FeedDecs in flight` (`0x8004d617`) ≤ `--max-inflight`. Together with the lead this keeps vcavsrv's ring gate from ever refusing a write, so VcAvWrite (which retries −ENOSPC for ever) never blocks.
   - Because PTS ≈ PCR + mux delay (0.7 s with ffmpeg), the real buffer is about lead + 0.7 s. Expect the lead to overshoot by up to one block (about 1.3 s at 25 Mbps).
6. **End of stream.** After EOF and the last write, the player drains until elapsed reaches the highest video PTS written (or the last PCR if there was none), or until elapsed has not moved for 1.5 s. Then it tears down. rc 0.
7. **Halt detection.**
   - Elapsed frozen for 4 s while data is pending → `DECODER HALT`, clean teardown, rc 11. Pending means either ≥ 0.5 s of written data is ahead of the clock, or a full/final block is ready but the in-flight gate keeps refusing it.
   - A frozen clock with nothing pending (the block is still filling from a slow input) is logged as an UNDERRUN and the player keeps waiting.
   - No picture within 10 s + lead after PLAY → rc 11, with a hint (wrong codec or PID; in A/V mode, a missing audio PID).
   - None of this runs while paused.
8. **Session limit (historical, solved 2026-11-28).** The limit came from unread server events filling the client socket; the player now drains them before each write, and `--max-writes` defaults to unlimited. With `UB820_DRAIN=0` or an explicit `--max-writes`, the old behaviour applies: vcavsrv delivers only 300 FeedDec transfers per session, and one write is one transfer. So:
   - 290 writes logs a WARNING.
   - At `--max-writes` (300) the player stops feeding, plays out what was delivered and exits with **rc 12**. The log gives `resume at input byte N (PCR t s)`.
   - At 4 MiB per write that is ~1.26 GB: about 6.7 min at 25 Mbps, about 2.8 min at 60 Mbps.
   - (Superseded by the event drain.) Seamless-renewal candidates considered before the cause was found:
     - A/V mode may itself retire the transfer entries. The first A/V run should check this with `--block 96256`: if it plays past ~31 MB, the limit is gone. Then raise `--max-writes`.
     - Otherwise, a STREAM `0x8004d61a` TermFeed re-arm + STREAM_IOCPLAY at in-flight 0 (with a visible glitch).
9. **Signals.** SIGTERM/SIGINT/SIGHUP are only delivered inside `pselect()`, never in the middle of a VcAv call. The original mask is restored around `VcAvCreate()`, so a vcavsrv the player spawns does not inherit the blocked set. They give a clean teardown and **rc 128+signal**. SIGPIPE is ignored.
10. **Teardown.** The order is:
    1. [AUDIO STOP];
    2. VIDEO STOP;
    3. STREAM reset;
    4. close the handles;
    5. `VcAvCtrl(5)`, `VcAvCtrl(1)`, `VcAvDelete`;
    6. MOC restore: Unmap, SetMonitorSelect(NONE), play mode 9 (a real change), home OSD preset `{0,0x222},{7,0},{0x1f,0}` + `{0x27,1}`.

    vcavsrv is never killed; it exits by itself.
11. **Watchdog.** This is a forked child that never touches vcavsrv. It covers two cases:
    - The main loop makes no progress for `--watchdog` s, for example while wedged inside VcAvWrite or an ioctl. The child SIGKILLs the player. vcavsrv then cleans up on the closed sockets, as after the TIMEOUT kills seen live. The child waits 2 s, restores the home routing, removes the FIFO and writes `state=done rc=137 reason=watchdog`.
    - The player dies while still routed (kill -9, crash). The child does the same restore and writes `rc=-1 reason=crashed`.

## Control FIFO

The player creates the FIFO with `mkfifo` (default `/tmp/ub820play.ctl`) and removes it at exit if it created it. It is read non-blocking on every loop iteration. Commands are one per line:

| command | effect |
|---|---|
| `stop` (or `quit`) | clean teardown, rc 0 |
| `pause` | VIDEO_IOCCONTROL sub 4 (`do_pause_on` → `AVD_ControlMode`). Feeding and halt detection pause too. **Untested live on this path.** |
| `resume` (or `play`) | VIDEO_IOCCONTROL sub 5 (`do_pause_off`) |
| `status` | writes the status file immediately |
| `audio <pid> [codec]` | The old in-stream audio switch, kept for a switch while paused and as `UB820_ASWITCH=avd`. It switches the audio track (A/V mode only; the codec comes from the PMT if omitted). The sequence is AUDIO STOP (TDAV filters off + AVD_Stop of **audio and video**), new AUDIO property, video unmute, AUDIO PLAY, video unmute. Feeding continues. Expect a picture freeze of up to one GOP plus an audio gap. Pacing then follows the wall clock until a new picture shows. Ignored in video-only mode, because A/V needs a restart. **Live-tested 2026-11-29** (10 switches + bursts); a switch before the previous one's picture returned now keeps the pacing clock running (it used to restart at the frozen elapsed and stall the feed for good). Since 2026-11-29 the launcher switches tracks with `reopen` instead, because this in-stream restart can halt a long-GOP 4K HEVC decode about 10 s later. |
| `reopen <fifo> <gen> [<apid> <acodec>]` | **In-session seek / audio switch** (2026-11-29). It stops the A/V decode, waits up to 1 s for in-flight transfers, resets the stream ring (0xd608) and sets the properties again. It then reads the new input from `<fifo>` (the launcher starts `ffmpeg -ss` into it), prebuffers 2 MB plus up to 4 MiB / 1.5 s (`UB820_REOPEN_PREREAD`), and sends AUDIO PLAY + STREAM PLAY. The vcavsrv session, MOC route and HDMI mode are kept. With a new `apid`/`acodec` it is an audio switch, with the guard below. The status reports `seek=<gen>:busy\|ok\|failed\|refused`. Refused in video-only mode. |

Example: `echo pause > /tmp/ub820play.ctl`, `echo "audio 0x1101 eac3" > /tmp/ub820play.ctl`. The launcher drives
`reopen` through `ub820run.sh --seek POS [PID CODEC]` / `--aswitch PID CODEC`. It writes the ctl FIFO with a 2 s cap,
because a FIFO left behind by a killed player has no reader.

**Audio-switch guard.** If the new track shows no picture within 13 s, or the decode halts (4 s frozen with data
pending) within `UB820_ASWGUARD` (45 s), the player switches back to the previous track. It writes an OSD message
(`/tmp/ub820osd.msg`) and repairs line 2 of `/tmp/ub820run.cur`. A second failure exits rc 13.

**Warm-up start** (2026-11-29). When a launcher seek template exists (`/tmp/ub820run.seekcmd`) and the play has
audio, the first session starts silent, with audio on the unused PID 0x1107 and `sync=1` in the status. A child
process watches HDMI 0xef through shared memory, because a MOC RPC can block for seconds during a mode switch.
Once HDMI has been stable for `UB820_SYNCHOLD` − `UB820_SYNCEST` ms (5000 − 1000), the player runs
`ub820run.sh --seek base <pid> <codec>`, an in-session restart at the start position on the real track. The
warm-up's video is muted right after its PLAY (`UB820_WARMMUTE=0` = off), and the restart unmutes it. If the restart
has not happened within 15 s, the real track is switched in live. `UB820_WARMUP=0` or `UB820_SYNCHOLD=0` turns the
warm-up off. In-session seeks and switches never warm up.

## Status file

`/tmp/ub820play.status` is rewritten about once a second, and on `status`, via a temp file + rename. It is one line:

```text
state=playing pos=12.345 elapsed=13.745 bytes=46137080 in=48234220 writes=11/2147483647 lead=3.120 inflight=0 codec=hevc route=4k audio=0x1100/eac3 rc=-
```

| field | meaning |
|---|---|
| `state` | `init` `prebuffer` `playing` `playing-paused` `draining` `stopping` `done` |
| `pos` | seconds since the first video PTS |
| `elapsed` | raw display PTS in seconds (includes the stream's start offset, about 1.4 s with ffmpeg) |
| `bytes` | bytes written to vcavsrv |
| `in` | input bytes consumed |
| `writes` | used / budget |
| `lead` | PCR lead in seconds |
| `audio` | `pid/codec` or `none` |
| `rc` | exit code once `done`, else `-` |
| `seek` | `<gen>:busy\|ok\|failed\|refused` for the last `reopen` |
| `sync` | `1` while the warm-up / loading hold is on (subovl shows its opaque loading screen) |
| `reason` | optional: `stop-command`, `signal`, `halt`, `no-picture`, `write-failed`, `audio-switch-failed`, `watchdog`, `crashed` |

## Exit codes

| rc | meaning |
|---|---|
| 0 | end of stream, or `stop` |
| 1 | usage / unknown codec |
| 2 | input error (no TS packets, M2TS) |
| 3 | library load failed |
| 4 | MOC routing failed |
| 5 | vcavsrv not reachable |
| 6 | handle open failed |
| 7 | property set failed |
| 8 | unmute health probe failed: **reboot the player** |
| 9 | PLAY (or the A/V start / audio switch) failed |
| 10 | VcAvWrite failed |
| 11 | decoder halt / no picture |
| 12 | session transfer budget used: input truncated (resume offset in the log) |
| 13 | an audio switch failed and so did the switch back; the launcher restarts at the position on the track in the status |
| 14 | an in-session `reopen` failed after the old feed stopped, or a halt within 30 s of a reopen; the launcher does a classic restart at the target |
| 128+N | stopped by signal N |
| 137 | killed by the watchdog |

## Known limits

- **4KOTT tears down the home UI.** ub820play's own restore brings back the pool and `ACEMGR Run`, but not the home's ADS resources. The launcher runs `homerestore` after a 4KOTT session, which brings the home back (2026-11-28). A ≤ 1080p `--hd` run leaves the home intact. **Do not use the YouTube DIAL start/stop for recovery:** it leaves a SysV semaphore held and AVD in a bad state (LOG 2026-11-27 ~18:30).
- **A vcavsrv crash while AVD is open needs a reboot.** It leaves stale SHMAVD/avccdd state behind. rc 8 at the health probe is the symptom.
- **Seeking** is the `reopen` command (in-session). It lands on the keyframe before the target, so up to one GOP is repeated. The classic stop + `ffmpeg -ss` restart is kept as a fallback (`UB820_FASTSEEK=0` in the launcher).
- **Validation so far:** the player was only exercised on the host, against stub vcavsrv/MOC libraries. Tested: file and stdin input, a tiny file, garbage and mid-stream resync, SIGTERM, every FIFO command, the 290/300 limit, halt, the watchdog, kill -9 recovery and A/V track switching. Since then it has run on the device daily (4K HDR, seeks, switches, warm-up start).

## Jukebox mode (audio only, 2026-11-30)

`ub820play --jukebox [--ctl P] [--status P] [--rate 48000|44100] <pcm | ->` plays raw **s16le stereo PCM** with no
video and **without vcavsrv**. It uses libavd's jukebox (`AVD_Open` JUKEBOX, `AVD_StartJukebox` a_type 0x14 = LPCM),
fed through rtsc buf → ch → stout00 → `/dev/dtv/tdavav0`, which is the stock USB player's WAV path. The process is
still named `ub820play`, so `pidof ub820play`, the ctl FIFO and the status file work as they do for films. Background:
[docs/MUSIC-PLAYER.md](../../docs/MUSIC-PLAYER.md).

- **ctl:** `stop`, `pause`, `resume`, `reopen <fifo|file> <gen>` (drops the queued audio and restarts the jukebox at
  the same sample rate, ~0.2 s), `status`.
- **status:** `state=prebuffer|playing|draining|done[-paused] pos= elapsed= bytes= lead= inflight= codec=pcm
  route=jukebox audio=pcm/48000 rc= [reason=] [seek=G:ok|refused|failed]`. `pos` is the seconds of the current
  generation actually played. The clock is anchored to the audio buffer's read pointer once per generation.
- **Exit codes:** 0 end or `stop`; 3 libraries; 20 `AVD_Open`; 21 `AVD_StartJukebox`; 22 rtsc/TDAV setup or a write;
  23 no drain (the decoder never read the audio buffer); 24 input; 128+N signal.
- **Environment (debug):**
  - `UB820_JB_STEP=1|2`: open/close only, or start/stop without a feed.
  - `UB820_JB_ENDIAN` (1 = little endian, the default; 0 = big), `UB820_JB_ATYPE` (0x14), `UB820_JB_CHCODE` (2),
    `UB820_JB_QCODE` (1).
  - `UB820_JB_LEAD_MS` (1500): audio kept ahead of the play clock.
  - `UB820_JB_ROUTE`: the MOC routing.
    - `divx` (the default) is the film / black-video routing: play mode 7, the DIVX widget and `BindDecoder(0, 0x12)`,
      restored at exit like a film.
    - `audio` is only `BindDecoder(0, 0x17)`, as the stock MP3 player does.
    - `none` skips routing.
    - `divx` and `audio` also send the stock player's 9-attribute PCM stream report.
  - `UB820_JB_REOPEN_RESTART` (1), `UB820_JB_EVENTS` (0 = no AVD event thread), `UB820_JB_NODRAIN_FAIL` (1),
    `UB820_JB_STALL_MS` (6000).
- **Status:** the decoder consumes the PCM in real time (its read pointer advances at exactly 192 kB/s), but nobody
  has listened to it on HDMI yet. The music player uses it only when the opt-in flag is set, and falls back to the
  black-video path if it fails.
