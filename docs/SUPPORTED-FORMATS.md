# Native media player: supported formats (updated 2026-12-03)

Quick reference for the native player on a DP-UB820. The player is ffmpeg on the device, feeding Panasonic's own
hardware decoder through vcavsrv. Every row was tested on one unit, connected over HDMI to a 4K TV and a soundbar,
unless the status says otherwise. Background: [NATIVE-PLAYER.md](NATIVE-PLAYER.md),
[NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md), [HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md),
[MUSIC-PLAYER.md](MUSIC-PLAYER.md).

**Status:**
- ✅ **Working**: tested on the player.
- 🟡 **Should work**: hardware or decoder support is there, but no file was tested, or a catch is noted.
- ❌ **Doesn't work**.

## Resolution, frame rate and HDMI output

The output resolution is always 2160p. With the player's resolution setting on AUTO, lower resolutions are upscaled by
the player itself, the same as for a 1080p Blu-ray. The output rate follows the film.

| Source | Frame rate | HDMI output | Status | Notes |
|---|---|---|---|---|
| 2160p (4K) | 23.976 / 24 | 2160p24 | ✅ | smooth, 1 picture per frame (24.0/s measured) |
| 1080p and 1080p letterboxed (1920x800, 1920x1040…) | 23.976 / 24 | 2160p24 (upscaled) | ✅ | since 2026-11-30 on the HD route. On the old all-4KOTT route, 1920x1040 films dropped back to 2160p50 at the first picture |
| 720p | 50 | 2160p50 | ✅ | |
| 1080p | 25 | 2160p50 | ✅ | each frame shown twice, correct cadence |
| SD 480 (DVD rip) | 29.97 | 2160p60 | ✅ | |
| SD 576 (DVD rip) | 25 | 2160p50 | ✅ | |
| 1080p / 2160p | 29.97 / 30 / 59.94 / 60 | 2160p60 | 🟡 | same 60 Hz path as the SD 29.97 case; no file tested |
| 2160p | 50 / 60 | 2160p50 / 60 | 🟡 | untested. Panasonic's own player stops at 4K 25/30p |
| 29.97 rips of 24p film (telecined, 3:2 pulldown baked in) | 29.97 | 2160p60 | ❌ | judder is in the file. An opt-in detect + decimate path exists but is off by default and not checked on the TV. Get a proper 23.976 copy instead |
| Native 1080p24 output (no upscale) | 24 | | ❌ | would need the player's Setup resolution to be changed, which we don't write |

A 24p film has one black-out at the start while the TV switches to 24 Hz. Since 2026-11-29 (evening) the player sets the HDMI
mode before PLAY, as the disc player does, so this happens behind the loading screen and the film then starts from its
first picture. If the TV has not switched after 7 s, the mode is requested once more (2026-12-01). Seeks and audio
switches don't cause another black-out.

**Routes (the 2026-12-01 HD-route picture regression was fixed on 2026-12-03, see
[HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md)):** ≤ 1080p SDR files play on the HD (DIVX) route, which keeps the home screen alive underneath. 4K, HDR,
hardware DivX/Xvid and films with lossless audio at 24p play on the 4KOTT route.

## HDR

| Format | Status | Notes |
|---|---|---|
| SDR | ✅ | |
| HDR10 (HEVC Main10) | ✅ | 4K HDR films, up to 94 Mbps. HDR files always take the 4KOTT route; for HEVC the launcher reads the colour description from the SPS |
| HDR10+ | 🟡 | plays as HDR10; whether the dynamic metadata reaches the TV is unknown |
| HLG | 🟡 | untested |
| Dolby Vision (in files) | 🟡 | untested; at best expect the HDR10 base layer |

## 3D

Untested: no 3D TV or 3D files here.

| Format | Status | Notes |
|---|---|---|
| Side-by-side / top-and-bottom 3D files (half or full) | 🟡 | to the player these are ordinary 2D video, so they should play now; the TV is switched to the matching 3D mode by hand. The player does not yet tell the TV the frame is 3D |
| Blu-ray 3D (H.264 MVC, frame packing, 1080p) | 🟡 | the player supports 3D Blu-ray discs, so the hardware decodes MVC and outputs frame packing. Not reached from our player yet: how the disc player feeds MVC and signals 3D over HDMI has not been looked at |
| 4K 3D (MV-HEVC) | ❌ | a different codec from MVC; nothing found so far suggests the decoder supports it, and few TVs accept a 4K 3D signal |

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
**Lossless mode** sends TrueHD and DTS-HD to the amp or soundbar as untouched bitstream. Since 2026-11-29 night it is
**automatic**: on when the player's Setup sends DTS/TrueHD as Bitstream. The web remote and the TV panel can force it
on or off.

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
| Dolby Digital Plus (E-AC-3) | copied | copied | ✅ | plays; DD+ / Atmos is working |
| LPCM, FLAC, Vorbis, Opus | → AC-3 | → AC-3 | ✅ | works, but lossy: no lossless PCM path for films yet (the music player's old BD LPCM path was silent by ear on 2026-12-01) |

**Audio track switching:** the AUDIO key cycles through the tracks with an on-screen label. It works during
playback, and the picture comes back in about 3.6 s.

## Subtitles

| Subtitles | Status | Notes |
|---|---|---|
| SRT, ASS/SSA, WebVTT, mov_text inside the file | ✅ | |
| Sidecar .srt / .vtt / .ass next to the file | ✅ | any container. Known gap: not loaded from NFS exports with 64-bit inode numbers (embedded tracks are fine) |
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
| NAS over NFS v3, read-only | ✅ | the default since 2026-11-30; several servers and shares |
| NAS over SMB2/3, read-only (own FUSE client) | ✅ | per server, or as a fallback when NFS fails |
| DLNA / UPnP servers ("Home Network") | ❌ | not in our player yet: it reads NFS and SMB shares directly. Panasonic's own DLNA player works, with its format limits. A DLNA client of our own is possible (UPnP browsing, then the same HTTP-stream path as any other source); not started |
| Music files: MP3, FLAC | ✅ | the music player (2026-11-30): albums, artists, queue, shuffle, repeat; gapless. Since 2026-12-03 the default output is **hi-res PCM at each track's own rate and depth** (44.1-192 kHz, 16/24-bit, stereo), bit-exact to HDMI; tested at 44.1/16, 44.1/24, 48/24 and 96/24. Dolby Digital 2.0 is the alternative |
| Music files: AAC/M4A, ALAC, Ogg Vorbis, Opus, WAV, AIFF, WMA, MKA, MP2 | 🟡 | indexed, and the music ffmpeg has the decoders; no file of each tested |
| Photo files | ❌ | not handled; use Panasonic's player |
| Long films (the old 300-transfer session limit) | ✅ | solved: the limit was unread server events, which the player now drains |
| Slow network | ✅ | a 96 MB RAM read-ahead buffer rides out dips; "Network too slow for this file" is shown once if the input can't keep up |
| Seek: SKIP, arrow keys, jump to a time | ✅ | in-session, no extra HDMI change; lands on a keyframe up to ~3.5 s early |
| Resume ("Continue" list, newest 4) | ✅ | a play under 60 s keeps the old point |
| Front panel shows PLAY + running time | ✅ | |
| Loading screen hides the start-up | ✅ | very short blinks are possible while the TV changes mode; fewer on the HD route |
| Subtitle delay (UP/DOWN = ±0.25 s) | 🟡 | 2026-11-30; the on-screen message and the log were checked, the shift itself not yet by eye |
| Starts from the home-screen "Media" tile | ✅ | opens a chooser: Video Player or Music Player |
