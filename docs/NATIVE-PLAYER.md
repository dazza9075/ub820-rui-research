# Native media player for the DP-UB820 (hardware decode, our own code)

Status as of 2026-12-01. This page is the overview. It was written on 2026-11-28, and later corrections are marked
inline. Method and tooling only: no Panasonic binaries, keys or firmware in this repo.

**Later work, in order:**

- **2026-11-29, [NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md):** in-session seek and audio switch, the Matroska PTS
  fix, 24p at 24 pictures/s, front-panel PLAY + counter, resume store, boot auto-load and a home-screen "Media" tile.
- **2026-11-29 evening to 12-01, [HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md):** a per-file HD (DIVX) or 4KOTT route, the HDMI mode
  set before PLAY (and its 2026-12-01 retry), automatic lossless, and lossless + 24p films kept on 4KOTT.
- **2026-11-30, [MUSIC-PLAYER.md](MUSIC-PLAYER.md):** the music player, its library index and the audio-only jukebox.
- **2026-11-30, [DIAGNOSTICS.md](DIAGNOSTICS.md):** the memory footprint (bundle linked from flash), the Prime Video
  crash (console log level), and the kernel-log tools.
- **2026-11-29 night to 11-30, [§ Streaming, NAS and stop fixes](#streaming-nas-and-stop-fixes-2026-11-29-night-to-2026-11-30)** below: the read-ahead
  buffer, NFS, Wi-Fi steering and the HOME-stop hang fix.

## Architecture

```text
USB / NAS file → ffmpeg (static, armv7, on the player) → MPEG-TS (PCR, video PID 0x1011, audio 0x1100+i)
        → ub820buf (RAM read-ahead, since 2026-11-30)
        → ub820play (stdin) → libvcavif → vcavsrv (Panasonic VieraCast A/V server) → libavd → HW decoder
```

- **vcavsrv stream type 0 (raw 188-byte TS).** Type 0 is the only path that runs long. vcavsrv's own chunk/PES path (type 2) halts after 300 pictures.
- **MOC routing** (libmoc over RPC to mocserver) makes the decoder visible:
  - 4K: play mode 8 + SW_VIDEODL (0x13) = the "4KOTT" use case. apl_mgr tears down the home UI. Every file used it from 2026-11-28 to 2026-11-30.
  - HD: play mode 7 + SW_DIVX (0x12). The home UI survives. On 2026-11-28 gserver kept redrawing the home over the video, so it was dropped.
  - **Correction (2026-11-30):** the HD route is back, per file, for ≤ 1080p SDR. subovl now owns plane 7 during play, and `vcavsrv`'s two audio report sites are retyped for the DIVX attribute table. HDR, hardware MPEG-4 and lossless + 24p films stay on 4KOTT. See [HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md). **2026-12-01:** the HD route regressed to sound without picture; workaround `/conf/ub820.no_hdroute`.
- **Home restore after 4K:** an AM "go home" event (c:59 f:42004, payload 11) over libev to apl_acemgr's queue, then `ACEMGR_PlayerExecFunc(5 /*ONPLAY*/)` from libacemgr.so (preload libapl_envlib.so for `apl_dbg_output_check`). See `examples/player/homerestore.c`.
- **Audio:** VIDEO property +0 = 2 (A/V). AUDIO property 0x20 bytes (GET 0x4020d704 / SET 0x8020d703): +0 = 2, +2 = vcav codec, +4 = PID, +0x1c = fs.
  - vcav codecs: 0 AAC, 1 AC-3, 2 MPEG audio, 8 E-AC-3.
  - Start order: video unmute → video play → audio unmute → audio PLAY → stream PLAY.
  - Switching tracks: since 2026-11-29 an in-session `reopen` at the current position on the new track (the old in-stream audio stop → new property → audio play is a fallback only).
- **The "300 transfers" wall (solved).** vcavsrv pushes an unsolicited 8-byte event (`06 00 00 00 00 00 00 00`) onto the client's STREAM socket for every transfer. If the client never reads them, the socket buffer fills after ~300, vcavsrv's send blocks and feeding stops; this looks like a 300-picture / ~40 MB limit. The fix: before each write, read whatever is pending (FIONREAD) on the stream, video and audio fds. With that, a 94 Mbps 4K film played 3:37 in one session.
- (Historical) Before the fix, the workaround was 300 transfers per vcavsrv session. The deployed player has no transfer limit any more, so session renewal no longer triggers.
  - Use 4 MiB writes (one write must be ≤ ~4.37 MB): ~1.26 GB per session.
  - Past that, ub820play stops cleanly (rc 12) and the launcher resumes with `ffmpeg -ss`.
- **Pacing:** keep the PCR written no more than a few seconds ahead of the server's elapsed clock (ioctl 0x4004d610). VcAvWrite retries -ENOSPC forever, so never let it block.

## Smooth playback: what caused the periodic stutter (2026-11-28)

Measured with a decoder-clock log (`UB820_ELLOG`). A stall shows up as the elapsed clock freezing for 0.2–0.4 s and then catching up.
1. **Large writes:** 1 MiB writes with up to 2 in flight are smoother than 4 MiB.
2. **ffmpeg sharing the decoder's CPUs while it transcodes audio.** The same TS from RAM was clean; with any ffmpeg transcode running alongside, it stalled every ~5 s.
   - `nice` and `SCHED_IDLE` did not help.
   - Pinning the streaming ffmpeg to CPU 2 (`runlow -c 0x4`, `examples/player/runlow.c`) did.
   - Software *video* transcodes stay unpinned, because they need all cores.
3. **ffmpeg 7.1 + Matroska:** B-frames get DTS == PTS, and the "non-monotonic DTS" fix-up then corrupts their PTS. The DTS is rebuilt with the `setts` bsf in the demuxer's own 1 ms time base.
   - **Correction (2026-11-29):** the first form, `setts=dts=<expr>` alone, was wrong. Without `pts=`, ffmpeg 7.1's setts also sets PTS to the input DTS, which erased B-frame order and played B-pyramid H.264 at 18 pictures/s. The fix is `setts=pts=max(PTS\,<expr>):dts=<expr>`, with 12 frames of headroom after `-ss` (see NATIVE-PLAYER-POLISH.md §2).
   - The frame period comes from the header, or is measured from 150 packets when the header says "1k fps".
4. **Start-up:** read 8 MiB ahead before PLAY, and start at the first video frame when audio starts earlier.
   - Black Hawk Down: audio at 0 s, video at 1.36 s, which froze the picture for 1.2 s.

## Remote control during playback

The 4KOTT route tears down the home UI, so no app gets the remote's keys. (On the HD route, since 2026-11-30, the home stays alive under the film; the daemon then also blocks OK, LEFT and RIGHT from apl_mgr, see [HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md) §1.3.) Every key source ends in one router inside apl_mgr: IR (`/dev/dtvrec/rmcd`), CEC and LAN.
- `examples/player/ub820keys.c` opens a **perf hardware breakpoint** (`PERF_TYPE_BREAKPOINT`, execute) on that router instruction in every apl_mgr thread.
- At each hit it reads the key code from apl_mgr's memory (`/proc/<pid>/mem`) and maps it to player commands.
- It refuses to attach unless the instruction bytes match the expected firmware build.
- **PLAY needs blocking.** apl_mgr also hands PLAY to Panasonic's media manager, which shows an "insert media" dialog and then takes the screen back.
  - A perf breakpoint is asynchronous, and the router re-reads the key a few instructions later, so it cannot stop this.
  - So the key thread (apl_mgr's main thread) is **ptrace**d with a hardware breakpoint (compat `PTRACE_SETHBPREGS`).
  - At each stop a blocked key is rewritten in memory to one apl_mgr ignores. The daemon then steps over with a second breakpoint slot.
  - apl_mgr's code is never patched.
- **Safety.** A ptrace breakpoint left armed after the tracer dies is *not* removed by the kernel: the next key SIGTRAP-kills apl_mgr (tested on a dummy).
  - The daemon clears it on every exit path, including crash signals.
  - A guardian child (`PR_SET_PDEATHSIG`) clears it if the daemon is SIGKILLed. Tested live.
  - Test tools: `bptest.c`, `bpclear.c`.
- `subovl --osd` shows "Paused" while paused. The launcher always runs subovl, pinned to CPU 2.

## Lossless audio: why it came out as stereo PCM

mocserver (its AVIOLIB code) decides bitstream vs PCM and the channel count per output, from the stream attributes the player reports.
- vcavsrv reports only fs and a coding type: AC-3 → Dolby, E-AC-3 → its own value, **everything else → PCM**. It sends no channel layout.
- So DTS-HD MA and TrueHD are announced as PCM with no layout, and every output becomes a 2-channel downmix.
- Changing the reported coding-type constant in vcavsrv's report function changes what mocserver does. For DTS-HD MA the console shows the IEC output switching from `pcm 2D` to `dts`.
- The console line `[AVIOLIB]H(..)I(..)A(..)` decodes as `(path|coding,fs,channels)` for HDMI, IEC and analogue.
- **Correction (BD-disc comparison):** that line is not the HDMI output.
  - On a 4K disc, mocserver's monitor attributes show what the disc player sets: HDMIOUT coding type 6 (TrueHD) or 8 (DTS-HD MA), the bitstream flag, and 7.1 for TrueHD.
  - With the patched coding type, our playback still reads HDMIOUT = PCM, 2ch, and the soundbar shows stereo PCM.
  - The decoder-open patch alone was not enough.
- **Solved (2026-11-29): lossless bitstream works.** TrueHD/Atmos, DTS-HD MA and DTS:X reach the soundbar.
  - vcavsrv reports the coding type twice:
    1. When the audio decoder opens (the constant patched above).
    2. Again on every audio-info event from the DSP during play, from a small table indexed by the AVD codec (vaddr `0x1db88`, u16 entries).
  - That table maps everything except AC-3, MPEG and E-AC-3 to 2 (PCM). It overwrote the first report about a second into play, and mocserver re-decided 2-channel PCM.
  - Fix: set entries 5 (DTS core) → 4, 6 (TrueHD) → 6, 14 (DTS-HD HRA) → 7 and 16 (DTS-HD MA) → 8, plus the matching decoder-open constant.
    - mocserver then programs HDMI for HBR: `[HDMI] To : Bitstrem(HBR I2S) T-HD 768k`, and the monitor attrs read 0x9e = 6/8 with 0xa1 = 1.
  - No HDCP or "protected path" approval is involved. A plain stream-attribute report is enough.
  - Setup → Digital Audio Output must be **Bitstream**. On PCM, mocserver outputs multichannel PCM by design.
  - **Since 2026-11-29 night, lossless is automatic** when the Setup says Bitstream (read-only read of mocserver's key store). A manual on/off switch overrides it. See [HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md) §3.
  - The monitor attrs 0x9e/0xa1 are mocserver's HDMI request, not a read-back of the HDMI transmitter.
  - Remaining: each start still has about 1 s of silence while the soundbar locks onto HBR. Since 2026-11-29 seeks are in-session (no new stream, no HDMI change), and TrueHD stayed bitstream through a seek.

## Files (`examples/player/`)

| file | what |
|---|---|
| `ub820play.c` | the player: TS from file or stdin, PMT autodetect, PCR pacing, A/V start, ctl FIFO (stop/pause/resume/audio/reopen), in-session seek, HDMI mode preset (`--vf`), audio-only `--jukebox` mode, slow-input hint, status file, watchdog, clean teardown |
| `ub820run.sh` | launcher: probe with ffmpeg; per-file HD/4KOTT route; copy or transcode video (MPEG-2 for codecs the HW can't do) and audio (AC-3 for DTS/TrueHD/... unless lossless); all audio tracks on separate PIDs; subtitles; read-ahead buffer; resume and next episode; home restore |
| `media.cgi` | LAN web remote (busybox httpd, port 8822): Video, Music and Settings sections; library, search, now playing, pause/seek/stop, audio and subtitle switch, NAS servers (NFS/SMB) |
| `ub820music.sh` | music backend: library index (saved in flash), queue, session runner, status, the TV panel's text and the web JSON API ([MUSIC-PLAYER.md](MUSIC-PLAYER.md)) |
| `ub820buf.c` | RAM read-ahead buffer between the streaming ffmpeg and ub820play (up to 96 MB, memory-guarded) |
| `ub820keys.c` | remote-control keys during playback via hardware breakpoints in apl_mgr's key router (perf to observe; ptrace on the key thread to hide PLAY from apl_mgr; guardian child) |
| `bptest.c`, `bpclear.c` | ptrace hardware-breakpoint test, and clearing a breakpoint left armed |
| `keyinj.c` | inject a remote key into apl_mgr (used to close Panasonic's own player before ours starts) |
| `runlow.c` | run a command with CPU affinity / SCHED_IDLE / nice (used to pin the streaming ffmpeg) |
| `mocaprobe.c` | read-only libmoc probe of HDMI/audio monitor attributes |
| `subovl.c` | subtitle and OSD overlay: text and bitmap subtitles, loading screen, Paused, info panel and messages, drawn into a free OSD buffer (LOSD0) and timed from the player status ([subovl.md](../examples/player/subovl.md)) |
| `homerestore.c` | brings the home screen back after a 4K (4KOTT) session |
| `conscap.c` | captures /dev/console (TIOCCONS into a pty): mocserver/apl_* logs, live |
| `semfix.c` | releases a SysV semaphore whose holder died (recovery) |
| `ub820sub.sh`, `subdump.c` (+ `zlib/` inflate subset) | subtitle track switcher, and the paced subtitle extractor (text → SRT, PGS/DVD → BSUB bitmaps) |
| `vcavoutmode.c` | LD_PRELOAD shim for vcavsrv: sets libavd's video-out-mode select, so 24p plays one picture per vsync |
| `fipset.c` | front-panel text through the display server's NONDS resource: PLAY / PAUSE + running counter |
| `mocpoll.c`, `mocmon.c`, `mocset.c`, `mocreport.c` | read (or set) mocserver monitor attributes; `mocpoll` prints every change at up to 40 ms |
| `iosdprobe.c`, `exmemread.c`, `flipwin.c`, `flipclear.c` | read-only plane-address probe, OSD/plane memory reader, and plane-7 flip tools used by the overlay work |
| `nasmount.sh`, `smbfs/`, `nfsls.c` | NAS: mount helper for several servers (NFS v3 by default, SMB per server, SMB fallback), the read-only SMB2/3 FUSE client with a read-ahead ring, and an NFS export lister |
| `wifisteer.c` | moves the player's Wi-Fi off 2.4 GHz to the best 5 GHz access point of the same network |
| `ffmpeg/` | build scripts for the static film ffmpeg and the small music ffmpeg, and the music build's one-file mpegtsenc patch |
| `devdeploy.sh`, `ub820boot.sh` | push + md5-verify the built files to `/tmp` (optionally persist a `/work` bundle), and the idempotent boot loader for that bundle |

PC-side diagnostics (kernel-log stream, SysRq reports, health watcher) are in [`examples/diag/`](../examples/diag/README.md).

Comments in these sources cite the author's private working notes (`findings/*.md`, `LOG.md`, `resume.md`). Those
files are not published; the public write-ups of the same work are the docs linked at the top of this page.

Build: `zig cc -target arm-linux-gnueabihf.2.20 -O2 -s X.c -o X -ldl` (subovl also needs `-lm`).
- Log with write(2): glibc stdout/stderr data symbols crashed at load in zig builds.
- ffmpeg: static musl build (`zig cc -target arm-linux-musleabihf -mcpu=cortex_a7`), ~4.9 MB, with demuxers + parsers + bsfs, software decoders for legacy codecs, the mpeg2video/ac3 encoders and subtitle codecs.

## Format compatibility (tested)

- **Video, hardware decode:** MPEG-1/2, H.264 (to 4K), HEVC Main10 4K HDR10/HDR10+ (tiles, B-pyramid).
- **Video, hardware decode via a patched `vcavsrv` (2026-11-29):** MPEG-4 ASP (DivX 4-6/Xvid), SD to 1080p. ffmpeg-encoded streams with B-frames still go the software way.
- **Video, software → MPEG-2 on the fly:** MS-MPEG4v3 (DivX 3), FLV1, MJPEG, Theora (SD fine, 720p ≈ real time).
  - VP9 via the hardware path is rejected in TS mode, and software is too slow for HD.
- **Containers:** MKV/WebM, MP4/MOV, AVI, ASF, FLV, Ogg, MPEG-PS/TS/M2TS, WTV, raw ES.
- **Audio copied:** AAC-LC, AC-3, E-AC-3, MP2/MP3. HE-AAC and other AAC object types → AC-3 (2026-11-29).
- **Audio transcoded live to AC-3 640k:** FLAC, Opus, Vorbis, LPCM; and DTS, DTS-HD MA, DTS:X, TrueHD and Atmos when lossless is off.
- **Lossless passthrough (automatic since 2026-11-29 night when the Setup says Bitstream):** a 4-byte vcavsrv patch makes its "unknown codec" path return `vcav − 0x20` as the AVD codec (0x25 DTS, 0x26 TrueHD, 0x30 DTS-HD MA). With the coding-type table fix (above), HDMI bitstreams them: confirmed on a soundbar with TrueHD Atmos, DTS-HD MA and DTS:X.
- **Subtitles:** SRT/ASS/WebVTT/mov_text (embedded or sidecar), and bitmap PGS/DVD (2026-11-29, `subdump` + `subovl`).
- **Full-length films played end to end:** 1080p H.264 + DTS-HD MA; several 4K HDR HEVC + DTS:X/TrueHD films up to 94 Mbps; 720p MPEG-4 AVI.

The current, tabulated list is [SUPPORTED-FORMATS.md](SUPPORTED-FORMATS.md).

## Streaming, NAS and stop fixes (2026-11-29 night to 2026-11-30)

**Read-ahead buffer (`ub820buf`).**

- The launcher runs the streaming ffmpeg under `ub820buf 96`. It keeps up to 96 MB of ffmpeg's MPEG-TS output in RAM, so
  Wi-Fi dips, NAS disk spin-ups and the subtitle-extraction burst at a film start are absorbed before they reach the
  decoder. Data goes out as soon as it arrives, so starts and seeks are not delayed (a seek still took 0.8-1.1 s).
- **Memory:** the ring is an mmap, and consumed 1 MiB blocks are handed back with `MADV_DONTNEED`. Every second the fill
  limit is checked against MemAvailable; below 128 MB it shrinks (to at least 8 MB) and ffmpeg is not read until
  there is room.
- **Measured [M]:** on a 4K HDR film (~2.5 MB/s) the ring was full about 10 s after launch, which is about 38 s of film
  ahead, and it never ran empty in 2 minutes of play. MemAvailable was 157 MB while playing.
- Off: `UB820_BUFMB=0` or `/conf/ub820.nobuf`. Status: `/tmp/ub820buf.status`.

**HOME-stop hang (fixed).**

- After a stop with HOME, the home screen stayed black for ~15 minutes and the key daemon stayed hooked.
- **Cause:** `vcavsrv`, spawned by ub820play, inherited the input pipe and could outlive the player. `ub820buf` therefore
  never saw its reader go, and the launcher waited on it.
- **Fix:** `vcavsrv` now gets `/dev/null` as stdin, and the launcher ends the buffer as soon as the player exits (the
  exit status stays the player's). After a stop mid-play, every process was gone in under 5 s.

**NAS: NFS by default.**

- Each NAS server can be NFS v3 (the default) or SMB, switched with one click in the web remote's Settings.
- NFS mounts are read-only: `ro,vers=3,nolock,proto=tcp,soft`, under a kill timeout. If an NFS mount fails and an SMB
  login is stored, the share is mounted over SMB instead, and the page says so.
- `nfsls` lists a server's exports (what `showmount -e` does) for the share picker.
- Nothing is unmounted while a film or music plays; the change waits until playback stops.
- The SMB client got a pipelined read-ahead ring: 16 MiB, with 3 SMB2 reads in flight. Slow reads per 160 MiB dropped
  from ~40 to 2-4, and the data stayed identical through a forced Wi-Fi outage.
- **Known gap:** sidecar `.srt` files on NFS exports with 64-bit inode numbers don't load (see
  [subovl.md](../examples/player/subovl.md)). Embedded tracks are fine.

**Wi-Fi.**

- A high-bitrate 4K remux played badly at ~5 MB/s. The player had joined a far mesh node on 2.4 GHz, and its MT7668
  driver never roams by itself.
- `wifisteer` (in the boot bundle) moves it to the best 5 GHz access point of the same network, by a band kick and
  reassociation. In a test it went back to 5 GHz in 2 s and read at 30 MB/s.
- The launcher runs `wifisteer once` before a film when the link is on 2.4 GHz. Off: `/conf/ub820.nosteer`.
- If the input still can't keep up, the TV shows "Network too slow for this file" once per film.

**Smaller items.**

- Subtitle delay: UP/DOWN during playback = ±0.25 s.
- The info text no longer shows a literal `\302\273`.
- Unused lossless `vcavsrv` variants were pruned from the boot bundle.
