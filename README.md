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
  in normal readable RAM (`optee=0`) — reading others' frames is blocked only by **proprietary formats**
  (Hantro RFC "DTRC" compression + a non-standard VOC output tiling), not by access.

→ Full write-up, structures and how-to: **[`docs/NATIVE-ACCESS.md`](docs/NATIVE-ACCESS.md)**.
Open question on the decoded-frame format: **[`docs/decoded-frame-format-open-question.md`](docs/decoded-frame-format-open-question.md)**.
Example tooling (no keys/binaries): **[`examples/native/`](examples/native/)**.

## Repo layout
- `src/libjshook.c` — LD_PRELOAD interposer: logs AES key/iv/passphrase when `AjaxCeplay` decrypts
  (comm-gated, raw-syscall I/O, fail-safe). `*_memcpy_variant.c` also hooks the `setKey` memcpy.
- `src/bindmount.c` — tiny `mount(MS_BIND)` helper (busybox on-device lacks bind).
- `scripts/` — `sh820.py` (telnet shell client), `decrypt-rui.sh` (openssl AES-128-CBC), ELF/Thumb
  analysis helpers (`plt2.py`, etc.).
- `ghidra_scripts/` — headless decompile scripts used to locate the crypto (`CipherKey`, `setKey`).
- `firmware-recipes/` — the shell additions we inject (telnet supervisor + startrc hook). The
  region-free patches, busybox binary, and repack tool come from upstream — see below.
- `docs/` — METHOD.md (full walkthrough), CRYPTO.md (the RUI scheme), HARDENING.md (recoverable platform + live-edit loop + admin backend), UI-ARCHITECTURE.md (view-based UI + on-screen overlay findings).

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

## History / changes
Oldest first. Details are in the linked docs and the git log.
- **2026-11-23:** first release. Custom firmware recipe (region-free + telnet root shell), the RUI encryption
  analysis, and the `libjshook` key-capture method.
- **2026-11-25:** recoverable platform and live-edit loop (HARDENING), the view-based UI architecture, static per-file
  key derivation (CRYPTO), and a working on-screen admin panel.
- **2026-11-26:** custom Network Services launcher page. Native access: own armhf code on the player, calls into
  the closed AV libraries, OSD plane read/write. Plan for a native video player.
- **2026-11-27:** a working on-screen overlay and clock, and VcAv API notes.
- **2026-11-28:** the native media player. Hardware 4K HDR decode via vcavsrv raw TS, with on-device ffmpeg, a web
  remote, subtitles and a home-screen restore. The "300 transfers" wall was unread server events. Stutter causes
  fixed. Remote keys via hardware breakpoints in apl_mgr (PLAY hidden with ptrace). **Lossless HDMI bitstream**
  (TrueHD/Atmos, DTS-HD MA). NAS (SMB2/3 FUSE), OSD info panel, AAC → DD 5.1.
- **2026-11-29** ([NATIVE-PLAYER-POLISH.md](docs/NATIVE-PLAYER-POLISH.md)):
  - In-session restart for seeks and audio switches: no new session and no HDMI change; the picture is back in ~3.7 s.
  - Matroska `setts` PTS fix: ffmpeg 7.1 overwrote PTS with DTS, which gave 18 fps.
  - `-noaccurate_seek` A/V alignment; HE-AAC → AC-3.
  - Warm-up start hidden behind an opaque OSD loading screen, with a fast plane-7 re-check and a video mute.
  - 24p output at 24 pictures/s (libavd out-mode shim). Lossless bitstream kept across seeks.
  - Bitmap subtitles (PGS/DVD). The subtitle key is on POP-UP MENU (0x150), because the remote has no SUBTITLE key.
  - Front panel shows PLAY + a running timecode.
  - Resume store: at most 4 entries; a play under 60 s keeps the old entry, past 95 % drops it.
  - Boot auto-load from a `/work` bundle (MANIFEST md5, idempotent loader, one user-tweaks line).
  - Home-screen "Media" tile in place of Home Network, via a `require()` wrap of `pm_ex.getItemInfo`.
  - Lesson: `/conf` is a 1.5 MB jffs2 shared with the firmware and refuses writes at ~240 KB "free". Never keep
    backups there.
  - Pulldown (telecined 29.97 rip) detection + decimate path, off by default.

## Credits / upstream
- `WeebDataHoarder/pana-fw` — firmware decrypt/repack + region-free preset (the foundation).
- This repo adds: the telnet shell recipe, the RUI-encryption analysis, and the key-capture method.

## License
Original code here is MIT (see LICENSE). Panasonic trademarks/firmware are not included and remain
Panasonic's property.

- [docs/NETWORK-SERVICES.md](docs/NETWORK-SERVICES.md) — custom Network Services page + app launch + toggle.

- [docs/NATIVE-PLAYER.md](docs/NATIVE-PLAYER.md) — **a working native media player**: hardware 4K HDR decode via vcavsrv raw-TS, on-device static ffmpeg, audio/subtitles, web + on-screen remote (sources in `examples/player/`)
- [docs/NATIVE-PLAYER-POLISH.md](docs/NATIVE-PLAYER-POLISH.md) — 2026-11-29 player work: in-session seek/audio switch, warm-up start, PTS fix, 24p, front panel, resume, boot auto-load, home tile, `/conf` lesson
- [docs/SCREENSHOTS.md](docs/SCREENSHOTS.md) — **screenshots**: home Media tile, Media Library, resume, search, admin menu, PLAYBACK INFO panel, web remote and NAS settings
- [docs/SUPPORTED-FORMATS.md](docs/SUPPORTED-FORMATS.md) — **supported formats at a glance**: resolutions, frame rates / HDMI output, HDR, video and audio codecs, subtitles, containers (working / should work / doesn't work)
