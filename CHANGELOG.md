# Changelog

What was found or added, by date, oldest first. Details are in the linked docs and the git log. Method and tooling
only: no firmware, keys, binaries or decrypted Panasonic source are ever added to this repo.

## 2026-11-23

- First release: the custom firmware recipe (region-free + telnet root shell), the RUI encryption analysis, and the
  `libjshook` key-capture method ([METHOD.md](docs/METHOD.md), [CRYPTO.md](docs/CRYPTO.md)).

## 2026-11-25

- A recoverable platform and a live-edit loop ([HARDENING.md](docs/HARDENING.md)).
- The view-based UI architecture ([UI-ARCHITECTURE.md](docs/UI-ARCHITECTURE.md)).
- Static per-file key derivation ([CRYPTO.md](docs/CRYPTO.md)).
- A working on-screen admin panel ([ADMIN-PANEL.md](docs/ADMIN-PANEL.md)).

## 2026-11-26

- A custom Network Services launcher page ([NETWORK-SERVICES.md](docs/NETWORK-SERVICES.md)).
- Native access: own armhf code on the player, calls into the closed AV libraries, and OSD plane read/write
  ([NATIVE-ACCESS.md](docs/NATIVE-ACCESS.md)).
- A plan for a native video player ([native-player-plan.md](docs/native-player-plan.md), now historical).

## 2026-11-27

- A working on-screen overlay and clock ([OVERLAY-AND-CLOCK.md](docs/OVERLAY-AND-CLOCK.md)).
- VcAv API notes ([VCAV-API.md](docs/VCAV-API.md)).

## 2026-11-28

The native media player ([NATIVE-PLAYER.md](docs/NATIVE-PLAYER.md)):

- Hardware 4K HDR decode via vcavsrv raw TS, with on-device ffmpeg.
- A web remote, subtitles, and home-screen restore after 4K.
- The "300 transfers" wall turned out to be unread server events.
- Stutter causes fixed.
- Remote keys via hardware breakpoints in apl_mgr, with PLAY hidden from it using ptrace.
- **Lossless HDMI bitstream** (TrueHD/Atmos, DTS-HD MA).
- NAS over SMB2/3 (own FUSE client), an OSD info panel, and AAC → DD 5.1.

## 2026-11-29

Player polish ([NATIVE-PLAYER-POLISH.md](docs/NATIVE-PLAYER-POLISH.md)):

- In-session seeks and audio switches: no new session and no HDMI change.
- The Matroska `setts` PTS fix, and A/V-aligned seeks.
- HE-AAC → AC-3.
- 24p output at 24 pictures/s.
- Bitmap subtitles (PGS/DVD) on the POP-UP MENU key.
- Front-panel PLAY + timecode.
- Resume store.
- Boot auto-load from a `/work` bundle.
- A home-screen "Media" tile.
- The `/conf` storage lesson.
- Hardware MPEG-4 ASP (DivX/Xvid) through a patched vcavsrv.
- Supported-formats table ([SUPPORTED-FORMATS.md](docs/SUPPORTED-FORMATS.md)).
- Screenshots ([SCREENSHOTS.md](docs/SCREENSHOTS.md)).
- Evening: **HDMI mode set before PLAY**, as the disc player does it. Launch to picture went from ~25 s to 13-17 s,
  and the warm-up restart is now only a fallback ([HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md) §2).
- Night (into 2026-11-30):
  - Lossless becomes automatic when the Setup says Bitstream (read-only key-store read).
  - Subtitle delay nudge.
  - The SMB client gets a pipelined read-ahead ring.
  - `wifisteer` moves the Wi-Fi to 5 GHz.

## 2026-11-30

- **HD route ([HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md)):**
  - ≤ 1080p SDR films use the DIVX route again, per file, with `vcavsrv`'s audio reports retyped for that route.
    The home is never torn down, and 1920x1040 films keep 24p.
  - HDR (read from the HEVC SPS), hardware MPEG-4 and lossless + 24p builds stay on 4KOTT. The lossless + 24p builds
    showed a black picture on the DIVX route.
- **Music player ([MUSIC-PLAYER.md](docs/MUSIC-PLAYER.md)):**
  - Album grid, artists, now playing, queue, shuffle and repeat, on the TV and the web.
  - Audio-only output via a black still on the HD route, or via libavd's jukebox (opt-in, not yet verified by ear).
  - The library index is saved in flash, and only Rescan scans.
- **Media chooser:** Video Player and Music Player share one look in the admin panel and the web remote.
- **Read-ahead buffer** `ub820buf`: 96 MB, memory-guarded.
- **NAS:** NFS v3 by default, SMB per server or as a fallback, and an `nfsls` export lister.
- **HOME-stop hang fixed:** `vcavsrv` no longer inherits the input pipe.
- **Memory and diagnostics ([DIAGNOSTICS.md](docs/DIAGNOSTICS.md)):**
  - The boot bundle is linked from flash instead of copied to RAM (−23 MB).
  - The Prime Video crash was traced to the console log level: a quieter console exposed a decoder race in
    Panasonic's code. The change was reverted the same day.
  - The `exception-trace` serial spam is silenced.
  - A live kernel-log stream, `kdiag.sh` and a health watcher ([examples/diag/](examples/diag/README.md)).
- Not published in this repo: the Wi-Fi regulatory-domain work, firmware image builds, and the kernel-module ioctl
  tracer.

## 2026-12-01

- `ub820play --vf`: if HDMI has not switched 7 s after the format report, the format is reported again, and the wait
  is up to 14 s in all. A second film started right after another had played on the old mode with no picture.
- This repo: brought up to date with the work above; a changelog (this file), a docs index in the README, and stale
  claims corrected in place.

## 2026-12-01 (later)

- **HD-route regression:** films on the HD (DIVX) route play with sound but no picture, on any build, with or without
  24p. Workaround: the `/conf/ub820.no_hdroute` flag (every film on 4KOTT). Under investigation
  ([HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md)).
- **Music:**
  - AC-3 music verified by ear.
  - The LPCM option is silent by ear: leave it off.
  - The track encoder now follows the session's audio mode, which fixes silence after a mid-session LPCM toggle
    ([MUSIC-PLAYER.md](docs/MUSIC-PLAYER.md)).

## 2026-12-03

**On the player:**

- **HD route picture fixed.** Films up to 1080p SDR play on the HD (DIVX) route again, with picture, sound and the
  right shape (16:9, wide-screen and 4:3 checked on the TV). The cause: mocserver's DIVX attribute table had a picture
  size of 0x0 after a reboot, and nothing of ours filled it in. The player now reports each film's size there
  ([HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md)). The `no_hdroute` workaround is no longer needed.
- **Hi-res music is the default.** FLAC and other music goes out bit-exact at each track's own sample rate and bit depth
  (44.1-192 kHz, 16/24-bit, stereo), through the libavd jukebox, the stock WAV path. HDMI follows the rate: a
  `MOC_VideoFormat` attribute in the report releases an update that mocserver otherwise holds back. Before this, HDMI
  stayed at 48 kHz. Gapless within an album; about 2 s of silence when the rate changes between tracks
  ([MUSIC-PLAYER.md](docs/MUSIC-PLAYER.md)).
- **The Dolby Digital music mode shows Dolby again.** It now reports its own audio type instead of inheriting the last
  film's.
- **Admin panel:**
  - a **Wi-Fi Region** row (GB/US/DE/JP/Default). It is applied live when nothing plays. The web remote's Settings
    page has the same choice.
  - a read-only **Disc Region** row (for example "DVD 2   BD B"), read the same way the disc players read it.
  - See [ADMIN-PANEL.md](docs/ADMIN-PANEL.md).

**In the docs:**

- New [IDEAS.md](docs/IDEAS.md): a list of potential work, including suggestions from a forum discussion. They cover
  PUO off, resume, BD on DVD, TrueHD without a core, fast start / skip First Play, MGVC, a region menu, the NETFLIX
  button, a DLNA client and 3D. It also records what the disc-region research found: the remote combo unlocks
  Panasonic's own region service, and both disc players read the region at every disc start.
- [SUPPORTED-FORMATS.md](docs/SUPPORTED-FORMATS.md):
  - Dolby Digital Plus (E-AC-3) is now marked working: DD+ and Atmos are confirmed on the soundbar.
  - the DLNA row is clearer: our player reads NFS/SMB shares directly, and a DLNA client of our own is possible.
  - new 3D section (untested, no 3D TV): side-by-side/top-and-bottom files should play; Blu-ray 3D (MVC) is not
    reached from our player yet; 4K MV-HEVC is not expected.
- The Netflix background-preload switch-off from 2026-12-01 is now written up ([DIAGNOSTICS.md](docs/DIAGNOSTICS.md) §1;
  `netlctl.c`, `netlwatch.sh`).

## 2026-12-04

- **RUI crypto corrections** ([CRYPTO.md](docs/CRYPTO.md)):
  - All nine key-table slots are real keys. The slot this page called a dud is used by `libjs2.js`, which decrypts
    and re-encrypts byte-identically with it.
  - Each module ends in a partial block with a CFB-style tail. The old `openssl -nopad` one-liner dropped it, so
    decrypted modules were a few bytes short. `scripts/decrypt-rui.sh` now uses the new `scripts/ruicrypt.py`,
    which handles the tail and can re-encrypt.
- **The secure world is on, not off** ([NATIVE-ACCESS.md](docs/NATIVE-ACCESS.md),
  [CRYPTO.md](docs/CRYPTO.md)):
  - We used to read the boot parameter `optee=0` as "secure world disabled". It is actually the bootloader reporting
    that OP-TEE loaded successfully (0 = OK), and the player's TEE devices are present. The finding that decoded
    USB and disc frames sit in readable memory still stands; the reason is that those playback paths don't use
    secure video, not that the TEE is off. Streaming apps were not measured.
  - Most disc and DRM key handling is in Panasonic's closed kernel drivers and a hardware security engine, not in
    the secure world. OP-TEE is only proven in use for Widevine and one boot-time setup call.
- **Firmware map** ([FIRMWARE-MAP.md](docs/FIRMWARE-MAP.md)): all 488 programs and libraries in stock 1.82, sorted into
  keep / replaceable / unknown. About three quarters could in principle be replaced, but a full custom firmware would
  have to keep Panasonic's kernel, and the kept parts expect Panasonic's own app manager and UI protocols.

## 2026-12-12

- **Disc region change tested on the TV** ([IDEAS.md](docs/IDEAS.md), [ADMIN-PANEL.md](docs/ADMIN-PANEL.md)): a Region A
  Blu-ray showed "INVALID REGION" on a region B player. After the remote combo **OPTION x3, 2, 1** (DVD stays 2,
  Blu-ray becomes A) the player rebooted, the panel's Disc Region row read A, and the disc played. The button is
  OPTION, not MENU as we first wrote. The drive can't report its region while the player is in standby.
- `ub820region -r` prints the drive's whole reply, to compare before and after a change. Only the region value
  changed; no change counter is visible.
- **Change the disc region from the admin panel** ([ADMIN-PANEL.md](docs/ADMIN-PANEL.md)): on the Disc Region row,
  LEFT/RIGHT pick an area (for example "DVD 1 / BD A: USA, Canada"), OK twice changes it, and the player restarts.
  It sends exactly what the remote combo sends, and refuses while a disc is playing. `ub820region set` does the same
  from a shell, with a dry run by default.
- **Blu-ray region override, no drive change** ([ADMIN-PANEL.md](docs/ADMIN-PANEL.md)): a new panel row sets the region
  every Blu-ray sees (A, B or C) without touching the drive, so it can be switched freely. Tested with a Region B disc
  that showed only a black screen before. "All regions at once" doesn't work, because discs check for one exact value
  (`scripts/mobjdump.py` shows a disc's region check). An automatic mode that reads the disc's own check is next.
- **Automatic Blu-ray region** ([ADMIN-PANEL.md](docs/ADMIN-PANEL.md)): the Blu-ray row gains **Auto**. Each disc's own
  region check is run once each as A, B and C, and the disc gets the region that passes. Tested with a Region A and a
  Region B disc on a drive set to A; both play, swaps included, and the drive is never written
  (`examples/player/bdauto.c`).
- **DVD region research:** the region is kept by the player's kernel in a small protected record with no change
  counter, so changes appear unlimited; the community combo also overwrites the stored factory default. Whether the
  drive itself refuses wrong-region copy-protected DVDs is still to be tested with a Region 1 disc.
- **Stock firmware region combo** ([STOCK-REGION-COMBO.md](docs/STOCK-REGION-COMBO.md)): unmodified 1.82 firmware has
  a hidden 11-press infrared sequence that sets the DVD region (not Blu-ray). Three of its codes aren't on the normal
  remote, so it needs an IR blaster. From static analysis only, untested on a stock player.
- **External subtitles:** noted the community "UB820 Helper" project (RAM-only, stock 1.82/1.85, subtitles for disc
  playback) in [IDEAS.md](docs/IDEAS.md).
- **Firmware deep-dive, round 2 (offline static analysis):**
  - **Disc subtitles from USB:** Panasonic's own subtitle engine for Blu-ray playback reads `sub/sub.srt` from a USB
    stick and draws it over the film. Stock firmware hides it behind a switch that the community region-free preset
    already turns on (confirmed in the running processes). A TV test is next.
  - **DVD region:** the DVD software doesn't compare regions itself; it relies on the kernel, which skips its check
    after the community region combo. Discs whose own menus check the player's region can still refuse, so a
    one-byte RAM patch (report region 1) is ready for testing with a Region 1 disc.
  - **Hidden features:** mapped the start-up feature switches (one notable one still off: external DAC / high-rate
    audio options), the settings-memory bytes the region tools touch, and the front-panel service menus.
  - **Last 12 unidentified programs:** all identified (closed captions, stock file player, Japanese text input,
    recorder leftovers, dead code). No network listeners, telemetry or backdoors.

## 2026-12-13

- **Firmware deep-dive, round 3 (offline static analysis, nothing tried on the player yet, DRM skipped):**
  - **LAN remote:** Panasonic's built-in network remote has status queries as well as keys: one returns play state
    (stop/play/pause/FF/rewind/slow) and a counter, which is enough for a "now playing" line in a panel or Home
    Assistant. There are separate power on/off commands and a seek-to-time command. Stock firmware wants a per-request
    hash from a registered app; the community region-free build's patch skips that. Requests are accepted from the same
    subnet only. A DLNA renderer ("Play To") exists in the code; whether it is advertised is unchecked.
  - **Output controller:** maps the AV output service's commands. SDR→HDR10 and SDR/HDR10→Dolby Vision conversion exist
    but are only switched on by the Netflix app. There is an EDID override (deep colour, 24p, audio formats; no HDR),
    the HDR Optimizer only caps HDR10 metadata by TV type, and there are no hidden test patterns. The high-rate audio
    switch (off on the UB820, on for the UB9000) is read only at start-up.
  - **Blu-ray control:** the disc player takes chapter, title, time, audio, subtitle, angle and top-menu commands on its
    event queue without checking the sender, so a small native helper could drive them. Status is only pushed one way
    to the UI. The stop at the UHD splash after standby is the stock resume point: it is saved at standby and, for the
    same disc, the player waits for PLAY.
  - **Setup menus:** the menu builder was run in an emulator with this player's settings and matches the real EU menu.
    Almost nothing useful is hidden on EU models; the only candidates are IP Control (Control4 discovery) and US voice
    guidance. No secret key sequences in Setup.
  - **Fan and HDMI-CEC:** the fan follows SoC and drive temperatures and never stops while on; there is no safe quieter
    mode. TV-remote keys over CEC: subtitle, pop-up menu, angle and volume are dropped. A local program can wake the TV,
    switch its input or put it in standby through Panasonic's CEC service.
  - **Stock file player:** the real chain was identified. MKV with E-AC-3, TrueHD or Opus audio is refused; sidecar
    subtitles work for AVI/MKV only (SRT, MicroDVD, TMPlayer) and fail if the file starts with a UTF-8 BOM.
- **Why the menus are slow (measured, read-only):** during menu navigation the UI process used about 30 ms of CPU per
  key press and its threads were asleep almost all the time; CPU, GPU, RAM and storage were all mostly idle. The
  idle "load average ~12" is 12 Panasonic driver threads sleeping on events, not congestion. The delay is waiting
  (timers, animations, replies from other services), not computing. The GPU `always_on` tweak is near-useless
  ([HARDENING.md](docs/HARDENING.md)).
- **Menu bytecode format identified:** the UI engine is Mozilla **SpiderMonkey 1.8.0** (a 2007 pre-release,
  interpreter only, no JIT), not WebKit/V8. The precompiled `.js.cache` files are SpiderMonkey's standard serialized
  scripts (magic `0xDEAD0007`) with no extra wrapper, encryption or checksum, so standard knowledge of that format
  applies: they can be disassembled and decompiled, and edited caches load as long as the magic matches. No
  Panasonic code is published here.
- **Console access documented:** the UB820's serial header (P51903, 3.3 V, 115200 8N1) and pinout, and how to use
  `conscap` to capture the daemons' console output in software with no soldering ([DIAGNOSTICS.md](docs/DIAGNOSTICS.md) §6).

## 2026-12-15

- **BD external subtitles on the DP-UB420/UB424:** two causes found and worked around by
  [`tools/eslfix`](tools/eslfix/) v2: the subtitle plane opens before the single/double-buffer mode is known, and the
  subtitle text-buffer region (`0x333`) is not reserved on that model. eslfix lends it an idle reserved region chosen
  with the new [`tools/ucddwatch`](tools/ucddwatch/) ([`tools/ucddscan`](tools/ucddscan/) lists the regions).
  Confirmed working on a DP-UB420 with region `0x331`.

## 2026-12-18

- **Disc autoplay can be switched off:** the media manager `apl_medm`, not the Blu-ray engine, starts a disc on insert
  and at power-on. [`tools/noautoplay`](tools/noautoplay/) finds the two places by byte pattern and blocks them
  (one byte each), live in RAM or in a firmware file. The disc then waits on the Home Menu. Tested on a DP-UB820 with
  Blu-ray (insert and power-on from standby).
