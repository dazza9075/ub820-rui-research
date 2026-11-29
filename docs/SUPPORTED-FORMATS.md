# Native media player: supported formats (2026-11-29)

Quick reference for the native player on a DP-UB820. The player is ffmpeg on the device, feeding Panasonic's own
hardware decoder through vcavsrv. Every row was tested on one unit, connected over HDMI to a 4K TV and a soundbar,
unless the status says otherwise. Background: [NATIVE-PLAYER.md](NATIVE-PLAYER.md),
[NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md).

**Status:**
* ✅ **Working**: tested on the player.
* 🟡 **Should work**: hardware or decoder support is there, but no file was tested, or a catch is noted.
* ❌ **Doesn't work**.

## Resolution, frame rate and HDMI output

The output resolution is always 2160p. With the player's resolution setting on AUTO, lower resolutions are upscaled by
the player itself, the same as for a 1080p Blu-ray. The output rate follows the film.

| Source | Frame rate | HDMI output | Status | Notes |
|---|---|---|---|---|
| 2160p (4K) | 23.976 / 24 | 2160p24 | ✅ | smooth, 1 picture per frame (24.0/s measured) |
| 1080p and 1080p letterboxed (1920x800, 1920x1040…) | 23.976 / 24 | 2160p24 (upscaled) | ✅ | |
| 720p | 50 | 2160p50 | ✅ | |
| 1080p | 25 | 2160p50 | ✅ | each frame shown twice, correct cadence |
| SD 480 (DVD rip) | 29.97 | 2160p60 | ✅ | |
| SD 576 (DVD rip) | 25 | 2160p50 | ✅ | |
| 1080p / 2160p | 29.97 / 30 / 59.94 / 60 | 2160p60 | 🟡 | same 60 Hz path as the SD 29.97 case; no file tested |
| 2160p | 50 / 60 | 2160p50 / 60 | 🟡 | untested. Panasonic's own player stops at 4K 25/30p |
| 29.97 rips of 24p film (telecined, 3:2 pulldown baked in) | 29.97 | 2160p60 | ❌ | judder is in the file. An opt-in detect + decimate path exists but is off by default and not checked on the TV. Get a proper 23.976 copy instead |
| Native 1080p24 output (no upscale) | 24 | | ❌ | would need the player's Setup resolution to be changed, which we don't write |

A 24p film has one black-out at the start while the TV switches to 24 Hz. It happens behind the loading screen.
Seeks and audio switches don't cause another one.

## HDR

| Format | Status | Notes |
|---|---|---|
| SDR | ✅ | |
| HDR10 (HEVC Main10) | ✅ | 4K HDR films, up to 94 Mbps |
| HDR10+ | 🟡 | plays as HDR10; whether the dynamic metadata reaches the TV is unknown |
| HLG | 🟡 | untested |
| Dolby Vision (in files) | 🟡 | untested; at best expect the HDR10 base layer |

## Video codecs

| Codec | Decode | Status | Notes |
|---|---|---|---|
| HEVC / H.265 (Main, Main10, tiles, B-pyramid) | hardware | ✅ | up to 2160p |
| H.264 / AVC | hardware | ✅ | 360p to 2160p |
| MPEG-2 | hardware | ✅ | any container |
| MPEG-1 | hardware (MPEG-2 decoder) | ✅ | |
| MPEG-4 ASP (Xvid, DivX 4-6) | hardware | ✅ | SD to 1080p, B-frames, qpel, GMC. ffmpeg-encoded streams with B-frames fall back to software |
| DivX 3, FLV1 (Sorenson), Motion JPEG, Theora | software → MPEG-2 | ✅ | SD only |
| VC-1 | hardware | 🟡 | the decoder exists; no sample tested |
| VP8, H.263, RealVideo | software | 🟡 | decoders built in; untested |
| VP9 | | ❌ | the hardware rejects it, and software is too slow for HD |
| AV1 | | ❌ | no hardware decoder |

## Audio

The default output is the original track (bitstream) when the decoder takes it, otherwise Dolby Digital 5.1 (AC-3).
**Lossless mode** is a switch in the web remote. With it on, TrueHD and DTS-HD go to the amp or soundbar as
untouched bitstream.

| Audio | Default | Lossless mode | Status | Notes |
|---|---|---|---|---|
| Dolby Digital (AC-3) | bitstream | bitstream | ✅ | |
| Dolby TrueHD / Atmos | → AC-3 5.1 | bitstream | ✅ | Atmos confirmed on the soundbar; kept across seeks |
| DTS core | → AC-3 5.1 | bitstream | ✅ | |
| DTS-HD MA / DTS:X | → AC-3 5.1 | bitstream | ✅ | MA and DTS:X confirmed |
| DTS-HD HRA | → AC-3 5.1 | bitstream | 🟡 | build is there; no sample tested |
| AAC-LC (mono, stereo) | copied | copied | ✅ | |
| HE-AAC, multichannel AAC | → AC-3 | → AC-3 | ✅ | |
| MP3, MP2 | copied | copied | ✅ | |
| Dolby Digital Plus (E-AC-3) | copied | copied | 🟡 | plays; whether the soundbar sees it as DD+ / Atmos is untested |
| LPCM, FLAC, Vorbis, Opus | → AC-3 | → AC-3 | ✅ | works, but lossy: no lossless PCM path yet |

**Audio track switching:** the AUDIO key cycles through the tracks with an on-screen label. It works during
playback, and the picture comes back in about 3.6 s.

## Subtitles

| Subtitles | Status | Notes |
|---|---|---|
| SRT, ASS/SSA, WebVTT, mov_text inside the file | ✅ | |
| Sidecar .srt / .vtt / .ass next to the file | ✅ | any container |
| Blu-ray PGS (bitmap) | ✅ | |
| DVD VobSub (bitmap, incl. zlib-compressed MKV tracks) | ✅ | |
| DVB subtitles | ❌ | not supported |

The **POP-UP MENU** key cycles the subtitles: off → track 1 → track 2 … → off. The remote has no SUBTITLE key.

## Containers

| Container | Status |
|---|---|
| MKV, WebM (container only, VP9 video fails) | ✅ |
| MP4, MOV | ✅ |
| MPEG-TS, M2TS / MTS, AVCHD | ✅ |
| MPEG-PS (.mpg, .vob) | ✅ |
| AVI | ✅ |
| WMV / ASF, FLV, Ogg, WTV | ✅ |
| Raw H.264 / HEVC / MPEG-2 streams | ✅ |

## Sources and playback features

| Feature | Status | Notes |
|---|---|---|
| USB stick (FAT32), mounted read-only | ✅ | |
| NAS over SMB2/3, read-only (own FUSE client) | ✅ | several servers and shares |
| DLNA server ("Home Network") | ❌ | use Panasonic's own player for DLNA |
| Music and photo files | ❌ | not handled; use Panasonic's player |
| Long films (the 300-transfer session limit) | ✅ | handled by session renewal |
| Seek: SKIP, arrow keys, jump to a time | ✅ | in-session, no extra HDMI change; lands on a keyframe up to ~3.5 s early |
| Resume ("Continue" list, newest 4) | ✅ | a play under 60 s keeps the old point |
| Front panel shows PLAY + running time | ✅ | |
| Loading screen hides the start-up | ✅ | very short blinks are possible while the TV changes mode |
| Starts from the home-screen "Media" tile | ✅ | |
