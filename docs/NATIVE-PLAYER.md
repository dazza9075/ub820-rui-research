# Native media player for the DP-UB820 (hardware decode, our own code)

Status as of 2026-11-28 (afternoon), with corrections from 2026-11-29. Method and tooling only: no Panasonic binaries,
keys or firmware in this repo.

**2026-11-29:** in-session seek and audio switch, warm-up start behind an opaque loading screen, the Matroska PTS
fix, 24p at 24 pictures/s, front-panel PLAY + counter, resume store, boot auto-load and a home-screen "Media" tile.
See **[NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md)**.

## Architecture
```
USB file → ffmpeg (static, armv7, on the player) → MPEG-TS (PCR, video PID 0x1011, audio 0x1100+i)
        → ub820play (stdin) → libvcavif → vcavsrv (Panasonic VieraCast A/V server) → libavd → HW decoder
```
- **vcavsrv stream type 0 (raw 188-byte TS).** Type 0 is the only path that runs long. vcavsrv's own chunk/PES path (type 2) halts after 300 pictures.
- **MOC routing** (libmoc over RPC to mocserver) makes the decoder visible:
  - 4K: play mode 8 + SW_VIDEODL (0x13) = the "4KOTT" use case. apl_mgr tears down the home UI. **Now used for every file** (1080p, 720p and SD play fine on it).
  - (Old ≤1080p route: play mode 7 + SW_DIVX (0x12). The home UI survives and the OSD is cleared to alpha-0, but gserver keeps redrawing the home over the video, so it is no longer used.)
- **Home restore after 4K:** an AM "go home" event (c:59 f:42004, payload 11) over libev to apl_acemgr's queue, then `ACEMGR_PlayerExecFunc(5 /*ONPLAY*/)` from libacemgr.so (preload libapl_envlib.so for `apl_dbg_output_check`). See `examples/player/homerestore.c`.
- **Audio:** VIDEO property +0 = 2 (A/V). AUDIO property 0x20 bytes (GET 0x4020d704 / SET 0x8020d703): +0 = 2, +2 = vcav codec, +4 = PID, +0x1c = fs.
  - vcav codecs: 0 AAC, 1 AC-3, 2 MPEG audio, 8 E-AC-3.
  - Start order: video unmute → video play → audio unmute → audio PLAY → stream PLAY.
  - Switching tracks: since 2026-11-29 an in-session `reopen` at the current position on the new track (the old in-stream audio stop → new property → audio play is a fallback only).
- **The "300 transfers" wall (solved).** vcavsrv pushes an unsolicited 8-byte event (`06 00 00 00 00 00 00 00`) onto the client's STREAM socket for every transfer. If the client never reads them, the socket buffer fills after ~300, vcavsrv's send blocks and feeding stops; this looks like a 300-picture / ~40 MB limit. The fix: before each write, read whatever is pending (FIONREAD) on the stream, video and audio fds. With that, a 94 Mbps 4K film played 3:37 in one session.
- (Historical) Before the fix, the workaround was 300 transfers per vcavsrv session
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
The 4KOTT route tears down the home UI, so no app gets the remote's keys. Every key source ends in one router inside apl_mgr: IR (`/dev/dtvrec/rmcd`), CEC and LAN.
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
  - The monitor attrs 0x9e/0xa1 are mocserver's HDMI request, not a read-back of the HDMI transmitter.
  - Remaining: each start still has about 1 s of silence while the soundbar locks onto HBR. Since 2026-11-29 seeks are in-session (no new stream, no HDMI change), and TrueHD stayed bitstream through a seek.

## Files (`examples/player/`)

| file | what |
|---|---|
| `ub820play.c` | the player: TS from file or stdin, PMT autodetect, PCR pacing, A/V start, ctl FIFO (stop/pause/resume/audio/reopen), in-session seek, warm-up start, status file, watchdog, clean teardown |
| `ub820run.sh` | launcher: probe with ffmpeg; copy or transcode video (MPEG-2 for codecs the HW can't do) and audio (AC-3 for DTS/TrueHD/...); all audio tracks on separate PIDs; subtitles; session renewal; home restore |
| `media.cgi` | LAN web remote (busybox httpd): library, now-playing with live position, pause/seek/stop, audio-track switch |
| `ub820keys.c` | remote-control keys during playback via hardware breakpoints in apl_mgr's key router (perf to observe; ptrace on the key thread to hide PLAY from apl_mgr; guardian child) |
| `bptest.c`, `bpclear.c` | ptrace hardware-breakpoint test, and clearing a breakpoint left armed |
| `keyinj.c` | inject a remote key into apl_mgr (used to close Panasonic's own player before ours starts) |
| `runlow.c` | run a command with CPU affinity / SCHED_IDLE / nice (used to pin the streaming ffmpeg) |
| `mocaprobe.c` | read-only libmoc probe of HDMI/audio monitor attributes |
| `subovl.c` | text-subtitle overlay: SRT/WebVTT drawn with stb_truetype into a free OSD buffer (LOSD0), timed from the player status |
| `homerestore.c` | brings the home screen back after a 4K (4KOTT) session |
| `conscap.c` | captures /dev/console (TIOCCONS into a pty): mocserver/apl_* logs, live |
| `semfix.c` | releases a SysV semaphore whose holder died (recovery) |
| `ub820sub.sh`, `subdump.c` (+ `zlib/` inflate subset) | subtitle track switcher, and the paced subtitle extractor (text → SRT, PGS/DVD → BSUB bitmaps) |
| `vcavoutmode.c` | LD_PRELOAD shim for vcavsrv: sets libavd's video-out-mode select, so 24p plays one picture per vsync |
| `fipset.c` | front-panel text through the display server's NONDS resource: PLAY / PAUSE + running counter |
| `mocpoll.c`, `mocmon.c`, `mocset.c`, `mocreport.c` | read (or set) mocserver monitor attributes; `mocpoll` prints every change at up to 40 ms |
| `iosdprobe.c`, `exmemread.c`, `flipwin.c`, `flipclear.c` | read-only plane-address probe, OSD/plane memory reader, and plane-7 flip tools used by the overlay work |
| `nasmount.sh`, `smbfs/` | NAS: read-only SMB2/3 FUSE client and its mount helper (several servers) |
| `devdeploy.sh`, `ub820boot.sh` | push + md5-verify the built files to `/tmp` (optionally persist a `/work` bundle), and the idempotent boot loader for that bundle |

Build: `zig cc -target arm-linux-gnueabihf.2.20 -O2 -s X.c -o X -ldl` (subovl also needs `-lm`).
- Log with write(2): glibc stdout/stderr data symbols crashed at load in zig builds.
- ffmpeg: static musl build (`zig cc -target arm-linux-musleabihf -mcpu=cortex_a7`), ~4.9 MB, with demuxers + parsers + bsfs, software decoders for legacy codecs, the mpeg2video/ac3 encoders and subtitle codecs.

## Format compatibility (tested)
- **Video, hardware decode:** MPEG-1/2, H.264 (to 4K), HEVC Main10 4K HDR10/HDR10+ (tiles, B-pyramid).
- **Video, software → MPEG-2 on the fly:** MPEG-4 ASP/DivX/Xvid, MS-MPEG4v3, FLV1, MJPEG, Theora, VP9 (SD fine, 720p ≈ real time).
  - VP9 via the hardware path is rejected in TS mode.
- **Containers:** MKV/WebM, MP4/MOV, AVI, ASF, FLV, Ogg, MPEG-PS/TS/M2TS, WTV, raw ES.
- **Audio copied:** AAC-LC, AC-3, E-AC-3, MP2/MP3. HE-AAC and other AAC object types → AC-3 (2026-11-29).
- **Audio transcoded live to AC-3 640k:** DTS, DTS-HD MA, DTS:X, TrueHD, Atmos, FLAC, Opus, Vorbis.
- **Lossless passthrough (experimental):** a 4-byte vcavsrv patch makes its "unknown codec" path return `vcav − 0x20` as the AVD codec (0x25 DTS, 0x26 TrueHD, 0x30 DTS-HD MA). With the coding-type table fix (above), HDMI bitstreams them: confirmed on a soundbar with TrueHD Atmos, DTS-HD MA and DTS:X.
- **Subtitles:** SRT/ASS/WebVTT/mov_text (embedded or sidecar), and bitmap PGS/DVD (2026-11-29, `subdump` + `subovl`).
- **Full-length films played end to end:** 1080p H.264 + DTS-HD MA; several 4K HDR HEVC + DTS:X/TrueHD films up to 94 Mbps; 720p MPEG-4 AVI.
