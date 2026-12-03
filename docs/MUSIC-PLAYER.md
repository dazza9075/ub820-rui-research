# Music player on the DP-UB820 (2026-11-30)

The native media player gained a music section: an album-art grid, artist, album and track views, a now-playing
screen, a queue, shuffle and repeat. It is driven by the TV remote (in the on-screen admin panel) and by the LAN web
remote. Sources: `examples/player/ub820music.sh` (the whole backend), `examples/player/ub820play.c` (`--jukebox`),
`examples/player/ffmpeg/` (the small music ffmpeg and its one-file patch). Screenshots:
[SCREENSHOTS.md](SCREENSHOTS.md).

**Tags:** [M] = measured on the device, [C] = confirmed in code, [H] = host-tested only, [U] = untested.

## 1. Getting audio out without a film

The decoder path (ub820play → `vcavsrv` → libavd) was built for films. Several ways of sending audio only were tried,
each with a 25 s test track, the console captured and the mocserver monitor attributes polled.

| Stream | vcavsrv | Result [M] |
|---|---|---|
| AC-3 only, no video PID | stock | **fails.** The audio buffer fills but the display clock never starts: `vcavsrv` needs a video stream as the A/V clock master |
| black 720x576p25 MPEG-2 (100 kbit/s) + AC-3 2.0 640k | stock | **plays.** No HDMI mode change, and the home UI stays drawn on top |
| black video + BD LPCM, ffmpeg's plain MPEG-TS mux (stream type 0x06, several frames per PES) | lossless build | **no audio** (`ABB underflow` every 2 s) |
| black video + BD LPCM muxed the Blu-ray way: stream type **0x80**, one 5 ms frame per PES | lossless build | **decodes.** Not yet heard on HDMI |
| two tracks (FLAC + MP3) decoded back to back, one encoder, looped black still, AC-3 | stock | **plays** across the track boundary, ~6 % CPU, ~4-5 s to start |

**Design:**

- **Default since 2026-12-03: hi-res PCM** (flag `ub820music.hires`, in `/conf`). Each track is decoded and fed to the
  libavd **jukebox** (a_type 0x14, the stock WAV path) at its own sample rate and bit depth: 44.1-192 kHz, 16/24-bit,
  stereo. Nothing is resampled or dithered. Within an album it is gapless. When the rate changes between tracks, the
  jukebox is re-initialised (`AVD_InitFS`), with about 2 s of silence while HDMI re-locks. Multichannel files are
  mixed down to stereo for now.
  - **HDMI follows the rate.** On the DIVX use case, mocserver holds back a stream report's update flags until a report
    carrying `MOC_VideoFormat` (attr 0x10) arrives. The jukebox's PCM report to type 0x16 therefore also carries 0x10,
    with the value already stored, so the picture format doesn't change. Before this, AVIOLIB kept its idle `pcm,48`
    and HDMI ran at 48 kHz whatever the track. TV-verified: `H(MO|pcm,96,2D)` for a 96/24 album, and HDMI going from
    48 to 44.1 kHz between tracks.
- **Alternative: Dolby Digital.** A looped black still plus AC-3 2.0 640k on the HD (DIVX) route. The video plane is never shown: the
  admin panel or the home screen stays drawn on top, so the TV UI *is* the now-playing screen.
- **Old lossless option (flag `ub820music.lpcm`, superseded by hi-res):** BD LPCM 48 kHz/16-bit, muxed the Blu-ray
  way, through the lossless `vcavsrv` build. It was silent because that `vcavsrv` reported under type 0x19, while the
  DIVX route reads type 0x16, so HDMI followed a stale Dolby entry. A copy typed 0x16 is now bound for it.
- **The Dolby mode reports its own type too (2026-12-03).** With the HD route back, each HD film leaves its own audio
  type in the 0x16 table (an AAC film leaves PCM). An AC-3 music session then showed "PCM" on the soundbar. It now
  binds a 0x16-typed copy of the stock `vcavsrv`, so the soundbar gets Dolby Digital again.
- **The audio mode is fixed per session.** The track encoder follows the mode the session started in. Toggling LPCM
  mid-session used to make the next track AC-3 into the LPCM decoder, which was silent. Fixed 2026-12-01.
- In the old LPCM option, everything was resampled to 48 kHz (BD LPCM has no 44.1 kHz), and 24-bit sources were dithered to 16 bit.
- **Gapless by construction:** one continuous PCM stream per session.

### 1.1 The music ffmpeg

A second, small static ffmpeg 7.1 (~3 MB) handles music only; the film ffmpeg is untouched. It has the audio
decoders (ALAC included), mjpeg/png for cover art, and the `pcm_bluray`, `ac3` and `mjpeg` encoders. One source file
changes: `libavformat/mpegtsenc.c` writes `pcm_bluray` in plain 188-byte TS with stream type 0x80 and one frame per
PES, as its m2ts mode does (`examples/player/ffmpeg/ffmpeg-music-mpegtsenc.diff`).

## 2. Session pipeline

```text
feeder (sh loop over the queue):
  ffmpeg-music -ss S -i TRACK -map 0:a:0 -af aresample=48000:osf=s16:dither_method=triangular -ac 2 -f s16le -
-> ffmpeg-music -f s16le -ar 48000 -ac 2 -i - -stream_loop -1 -i ubm-black.mkv -map 1:v -map 0:a -c:v copy
     -c:a ac3 -b:a 640k (or pcm_bluray) -shortest -f mpegts -streamid 0:4113 -streamid 1:4352 -
-> FIFO /tmp/ubm/in.G -> ub820play --hd --apid 0x1100 --acodec 1|0x2b
```

- `ubm-black.mkv` is a 10 s black 720x576p25 MPEG-2 clip, made locally. Matroska loops without a timestamp gap; a
  looped TS had a one-frame gap at each wrap.
- **Track positions:** the feeder writes a timeline (queue index, stream start, start offset) from each decoder's
  `-progress` output, so `status` can map ub820play's `pos` to the track and the position in it.
- **Next, previous, jump, seek and shuffle** start a new generation into a new FIFO and send `reopen FIFO G` to the
  running player: same `vcavsrv` session, same HDMI mode. Measured [M]: next 0.7 s, seek 1.0 s. A cold start takes
  ~5 s.
- **Repeat** is applied by the feeder at each track boundary. ub820play reads far ahead (a whole track plus most of the
  next one 17 s after a start), so a repeat or shuffle change restarts the generation at the current position.
- **Films and music never run together.** Starting a film stops the music, and starting music stops a film.
- **Front panel:** the title scrolls, `PAUSE` while paused, HOME restored at the end.

## 3. Jukebox: audio with no video at all (opt-in)

The stock USB player plays WAV, LPCM, AIFF, MP3 and AAC through the libavd **jukebox**, not through `AVD_Play` [C].
`ub820play --jukebox` does the same from our process, with no `vcavsrv` and no video:

1. `AVD_Open` with the JUKEBOX type, `AVD_InitFS` (8 = 48 kHz, 9 = 44.1 kHz).
2. An rtsc buffer, channel and stream-out (`/dev/dtvrec/rtsc/...`) with the FLAC unit type, wired to
   `/dev/dtv/tdavav0`, as the stock MP3 writer thread does.
3. `AVD_SetEndianType` (little endian for WAV), then `AVD_StartJukebox` with a_type 0x14 (LPCM), 48 kHz, stereo,
   16-bit.
4. Feed: copy into the ring, queue the transfer, at most 3 in flight, completions on an EV queue.
5. Pause and resume with `AVD_ControlJukebox`; a reopen drops the queue and restarts the jukebox in ~0.2 s.

**Status [M]:** the decoder's audio-buffer read pointer advances at exactly 48000 × 4 B/s, stands still while paused
and moves on after a resume, and an 8 s test tone ends 8.0 s after the first transfer. **Nobody has listened to it on
HDMI yet.** It is switched on with the 0-byte flag `ub820music.jukebox` (in `/tmp` or `/conf`). If it fails
(rc 3, 20-23), the session falls back to the black-video path at the same queue entry and position. `vcavsrv`'s own
jukebox start was ruled out statically: it only sets MP3/AAC-style types and never opens `tdavav0` [C].

## 4. Library index

- **Sources:** mounted NAS shares named `Music` (NFS or SMB) and `Music/` on the USB stick. Shares named Music belong to
  the music player only; the video browser no longer lists them.
- **Index:** folder structure first (~15 s), then cover thumbnails, then tags, in the background. Tags are read with a
  32 KB probe. MP3s without a length header get their exact length from a packet copy to the null muxer (no decoding,
  ~750x real time), but only for queued tracks; the background scan does no whole-file reads.
- **The scan pauses while a disc, a streaming app or Panasonic's own video player runs, and while a film plays.** A
  background scan at full speed was one of the things in the way of Prime Video (see [DIAGNOSTICS.md](DIAGNOSTICS.md)).
- **No scan at boot (2026-11-30 evening):** the text index (~340 KB gzip) is saved to `/work/ub820music/lib.tgz` after
  the album list, every 500 tags and at the end, and is restored after a boot. Only **Rescan** scans. Cover thumbnails
  (~3.5 MB) don't fit in `/work`, so after a reboot albums show no artwork until a Rescan. The now-playing screen reuses
  the Rescan thumbnail instead of building a large cover from the album files.
- **Rescan is safe to press twice:** it takes over the running scan's lock before killing it, so a status poll in
  between can't start a second scan [H, M].
- **Progress is shown as it happens:** "Building the album list...", "479 albums ready. Album covers 12 of 220",
  "... (paused while a film plays)".

Bugs fixed on the way [M]: a duration parse that raced ffmpeg writing its output (most tracks showed no time), a USB
`Music` folder indexed three times on a case-insensitive filesystem, and a "film is playing" check that matched the
status polls themselves.

## 5. Front ends

**TV (admin panel):** the home-screen Media tile and the admin row open a chooser with **Video Player** and **Music
Player**.

- Music Player: Now playing, Albums, Artists, Shuffle all, Play the last queue again, Rescan.
- Both players share one look. The header is a breadcrumb with a position (`Music / Albums   7 / 479`). In the rows,
  yellow is selected, blue opens a list, green is an action, and amber is now playing or continue.
- Colour keys: RED = now playing, GREEN = the other player, YELLOW = rescan. BLUE is not used, because the home
  launcher also reacts to it.
- The panel's data comes from `ub820music.sh tv ...` through the admin CGI (see [ADMIN-PANEL.md](ADMIN-PANEL.md)).

**Web remote (`http://<player-ip>:8822/cgi-bin/media`):** the navigation is **Video | Music | Settings**. Both sections
use the same cards: Now playing, Browse and Library status. Settings holds the NAS servers, film lossless passthrough,
the music output switch (Dolby Digital or lossless PCM) and the remote-key help.

## 6. Open

- Multichannel FLAC (jukebox channel codes untested; stock's `AVD_Play` FLAC path is the alternative).
- 88.2/176.4/192 kHz files: no test files yet.
- IR PLAY/PAUSE/STOP keys for music.
- DLNA/UPnP browsing and playing to network speakers (research).
