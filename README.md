# DP-UB820 RUI research & homebrew firmware toolkit

Reverse-engineering notes and tooling for the **Panasonic DP-UB820** 4K Blu-ray player
(firmware model **A8640EU**, shared across UB420/UB820/UB9000). Documents how to build custom
firmware (region-free + a root shell) and how the encrypted "RUI" WebKit/JavaScript UI is
protected — and how to recover **your own** UI source on **your own** device.

> ⚠️ **What this repo is and isn't.** This is *method and tooling only*. It does **not** contain
> Panasonic firmware, Panasonic binaries, decrypted Panasonic UI source, or extracted keys.
> Those are Panasonic's copyrighted material and/or content-protection keys — run the tools on
> hardware **you own** to produce them locally. Do not redistribute them. For authorised
> research / interoperability / repair on your own device.

## What's been figured out

- The `.FRM` firmware is whole-file **AES-encrypted but not signed**, so repacked images flash and
  boot. (Firmware crypto + a region-free preset come from the upstream `pana-fw` project.)
- A minimal custom firmware adds a **busybox `telnetd` root shell** (port 23) and keeps region-free.
- The on-screen UI ("RUI") is a **WebKit + V8** app (engine binary `AjaxCeplay`). Its `.js` modules
  are a **second, separate layer of encryption**: **AES-128-CBC, IV=0, no padding**, via a native
  JS class `CipherKey.setKey()`. Keys are 16-byte windows over a key stream (shared across modules).
- The engine normally runs **pre-built `.js.cache` bytecode** (`0xDEAD0007`), so it never decrypts
  `.js` at runtime. **Trick:** ship firmware with the `.js.cache` deleted → the engine is forced to
  decrypt each `.js` on load → an `LD_PRELOAD` shim hooking OpenSSL `EVP_DecryptInit` logs the keys.
  Navigate the menus and you capture the key stream; decrypt your UI source offline.

## Native code & display control (2026-11)

With a root shell, you can run your **own compiled `armhf` code** on the player and drive the closed
vendor AV/graphics stack:
- **Call the closed vendor libraries** from your own binary (`dlopen`/`dlsym` + signatures cribbed from
  the stock AV binaries). Confirmed: HDMI/AV getters (read the connected sink's audio/EDID caps).
- **Write pixels to the 4K OSD plane** directly (`/dev/exmem`), and **read it back** for pixel-exact
  screenshots of the live UI / menus / playback overlays — the compositor's client path is off-screen,
  so direct plane VRAM access is the way.
- **Video pipeline mapped** (Hantro G2 → DTRC refs → VPE → VOC → HDMI). Decoded frames (incl. AACS) sit
  in normal readable RAM (measured for USB files and AACS discs; those paths don't turn on secure video, though
  OP-TEE itself is running) — reading others' frames is blocked only by **proprietary formats**
  (Hantro RFC "DTRC" compression + a non-standard VOC output tiling), not by access.

→ Full write-up, structures and how-to: **[`docs/NATIVE-ACCESS.md`](docs/NATIVE-ACCESS.md)**.
Open question on the decoded-frame format: **[`docs/decoded-frame-format-open-question.md`](docs/decoded-frame-format-open-question.md)**.
Example tooling (no keys/binaries): **[`examples/native/`](examples/native/)**.

## Native media player (status 2026-12-03)

A media player of our own runs on the unit. It streams files with an on-device ffmpeg and feeds MPEG-TS to Panasonic's
own hardware decoder through `vcavsrv`, so 4K HDR plays with no transcoding. Panasonic's own player can't play many of
these files. Sources are in [`examples/player/`](examples/player/).

| Area | What works |
|---|---|
| Video | H.264 and HEVC up to 4K HDR10 (up to 94 Mbps tested), MPEG-1/2, and DivX/Xvid in hardware. Older codecs are transcoded to MPEG-2 on the fly. |
| Routes | ≤ 1080p SDR plays on the HD (DIVX) route and keeps the home screen alive; 4K, HDR and lossless 24p films use the 4KOTT route. The 2026-12-01 HD-route picture regression was fixed on 2026-12-03 ([HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md)). |
| Output | 24p films go out at 2160p24 with one picture per frame. The HDMI mode is set before PLAY, behind the loading screen, as the disc player does it. |
| Audio | Lossless TrueHD/Atmos, DTS-HD MA and DTS:X bitstream, automatic when the Setup says Bitstream. Otherwise the original track or Dolby Digital 5.1. In-film audio switching. |
| Subtitles | Text and bitmap (PGS/DVD), embedded or sidecar. Switched with POP-UP MENU, with a delay nudge. |
| Control | TV remote (via hardware breakpoints in the key router), a LAN web remote, seek, pause, resume points, next episode, and front-panel time. |
| Sources | USB, and a NAS over NFS (default) or SMB, with a 96 MB RAM read-ahead buffer and Wi-Fi steering to 5 GHz. |
| Music | Album grid, artists, now playing, queue, shuffle and repeat, on the TV and the web; gapless. Hi-res by default: FLAC and other files go out bit-exact at their own rate and depth (44.1-192 kHz, 16/24-bit), and HDMI follows the rate. |
| TV front end | A home-screen "Media" tile and an admin-panel chooser for Video Player and Music Player. |

The full format list is in [SUPPORTED-FORMATS.md](docs/SUPPORTED-FORMATS.md). For open items, see the "Open" sections
of each doc; ideas not yet started are in [IDEAS.md](docs/IDEAS.md).

## Documentation

New here? Start with [docs/WALKTHROUGH.md](docs/WALKTHROUGH.md): the whole project in order, from a stock player to today.

| Doc | Topic |
|---|---|
| [METHOD.md](docs/METHOD.md) | full walkthrough: custom firmware, key capture, UI decryption |
| [CRYPTO.md](docs/CRYPTO.md) | the RUI module encryption and the static per-file key derivation |
| [HARDENING.md](docs/HARDENING.md) | recoverable platform, live-edit loop, admin backend security |
| [UI-ARCHITECTURE.md](docs/UI-ARCHITECTURE.md) | the view-based UI engine, input ownership, on-screen overlay path |
| [ADMIN-PANEL.md](docs/ADMIN-PANEL.md) | the on-screen admin panel, and the media library in it |
| [NETWORK-SERVICES.md](docs/NETWORK-SERVICES.md) | custom Network Services page, app launch, toggle |
| [NATIVE-ACCESS.md](docs/NATIVE-ACCESS.md) | own armhf code, vendor library calls, OSD plane read/write, video pipeline |
| [decoded-frame-format-open-question.md](docs/decoded-frame-format-open-question.md) | open question: the decoded-frame format |
| [OVERLAY-AND-CLOCK.md](docs/OVERLAY-AND-CLOCK.md) | a working on-screen overlay and clock |
| [VCAV-API.md](docs/VCAV-API.md) | the VcAv (vcavsrv) client API |
| [native-player-plan.md](docs/native-player-plan.md) | the original player plan (historical) |
| [NATIVE-PLAYER.md](docs/NATIVE-PLAYER.md) | **the native media player: overview, architecture, files** |
| [NATIVE-PLAYER-POLISH.md](docs/NATIVE-PLAYER-POLISH.md) | 2026-11-29: in-session seek, PTS fix, 24p, front panel, resume, boot auto-load, home tile |
| [HD-ROUTE-AND-24P.md](docs/HD-ROUTE-AND-24P.md) | 2026-11-29 to 12-01: HD/4KOTT route per file, HDMI mode preset and retry, lossless routing |
| [MUSIC-PLAYER.md](docs/MUSIC-PLAYER.md) | 2026-11-30: the music player, jukebox audio path, library index |
| [DIAGNOSTICS.md](docs/DIAGNOSTICS.md) | 2026-11-30: memory footprint, the Prime Video crash, kernel-log tools; serial header pinout and console capture |
| [SUPPORTED-FORMATS.md](docs/SUPPORTED-FORMATS.md) | supported formats at a glance |
| [SCREENSHOTS.md](docs/SCREENSHOTS.md) | TV and web remote screenshots |
| [IDEAS.md](docs/IDEAS.md) | potential work, including community suggestions |
| [FIRMWARE-MAP.md](docs/FIRMWARE-MAP.md) | 2026-12-04: what a full custom firmware would have to keep; the secure world; boot order |
| [CHANGELOG.md](CHANGELOG.md) | what changed, by date |

## Repo layout

- `src/libjshook.c`: LD_PRELOAD interposer that logs the AES key/iv/passphrase when `AjaxCeplay` decrypts
  (comm-gated, raw-syscall I/O, fail-safe). `*_memcpy_variant.c` also hooks the `setKey` memcpy.
- `src/bindmount.c`: a tiny `mount(MS_BIND)` helper (the on-device busybox lacks bind). `src/aesrui.c`: a static
  encryptor for engine modules (admin panel backend).
- `scripts/`: `sh820.py` (telnet shell client), `decrypt-rui.sh` (openssl AES-128-CBC), ELF/Thumb analysis helpers
  (`plt2.py`, etc.).
- `ghidra_scripts/`: headless decompile scripts used to locate the crypto (`CipherKey`, `setKey`).
- `firmware-recipes/`: the shell additions we inject (telnet supervisor + startrc hook). The region-free patches,
  busybox binary and repack tool come from upstream (see below).
- `tools/ns-redirect.sh`: the persistent Network Services redirect toggle.
- `tools/tiwin6probe/`: traces `TiOpenDisplay(6)` (BD external subtitle display open), with source, reproducible build and SHA256SUMS.
- `tools/eslfix/`: fix for BD external subtitles (`sub/sub.srt`) on single-buffer models such as the DP-UB420: plane 6 open order and (v2) a donor for the missing text buffer region, with install/uninstall scripts.
- `tools/ucddscan/`: read-only list of the player's reserved memory regions (`UCDD_Get_MemInfo`), with source, reproducible build and SHA256SUMS.
- `tools/ucddwatch/`: read-only activity check of reserved memory regions (finds an idle donor buffer for eslfix), with source, reproducible build and SHA256SUMS.
- `tools/noautoplay/`: stops disc autoplay on insert and at power-on (two 1-byte patches found by pattern in the media manager, applied live in RAM or to a firmware file), with source, reproducible build and SHA256SUMS.
- `examples/native/`: native-access examples (vendor library calls, OSD plane, probes, the player skeleton).
- `examples/player/`: the native media player: player, launcher, subtitle/OSD overlay, key daemon, web remote, music
  backend, read-ahead buffer, NAS clients, boot loader and build scripts.
- `examples/diag/`: PC-side kernel-log stream, SysRq reports and health watcher.
- `examples/hbclock/`, `examples/*.js`, `examples/launch-helper.sh`: overlay clock and Network Services examples.
- `docs/`: see the table above.

## Reproduce on your own device

1. Get the repack toolchain: **WeebDataHoarder/pana-fw** (has the A8640EU firmware AES key +
   region-free preset). Build a static ARM `busybox` (busybox.net).
2. Build firmware = region-free preset + busybox + `firmware-recipes/` (telnet). Flash it
   (USB, MBR/FAT32 256MB–2GB, rename `PANAEUSB.FRM`, **Quick Start OFF**, rear port).
3. Cross-compile `src/libjshook.c` (armv7 hard-float) and add it as `/lib/libjshook.so` with
   `setenv LD_PRELOAD /lib/libjshook.so` in startrc; also delete the `*.js.cache` (that have a
   `.js` sibling) to force decryption.
4. Flash, boot, navigate every menu/app/disc. Pull `/tmp/jshook.log`, then
   `decrypt-rui.sh <enc.js> <keyhex>` (IV = 32 zero hex) to recover each module.

## History

Dated changes are in **[CHANGELOG.md](CHANGELOG.md)**. The git log has the details.

## Credits / upstream

- [`WeebDataHoarder/pana-fw`](https://github.com/WeebDataHoarder/pana-fw): firmware decrypt/repack and the
  region-free preset (the foundation).
- This repo adds:
  - the telnet shell recipe, the RUI-encryption analysis and the key-capture method;
  - the admin panel and Network Services work;
  - native access to the AV stack, and the native media and music player built on it.

## License

Original code here is MIT (see LICENSE). Panasonic trademarks/firmware are not included and remain
Panasonic's property. `examples/player/zlib/` is a subset of zlib (zlib license) and `examples/player/stb_truetype.h`
is from the stb libraries (public domain / MIT); both keep their own notices.
