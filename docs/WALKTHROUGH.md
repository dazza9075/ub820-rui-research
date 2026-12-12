# Walkthrough: from a stock DP-UB820 to today's features

This page puts the whole project in order, from a stock player to what runs on the unit today (2026-12-12). Each step
says what was done, why it mattered, and which doc or file has the method. Read it first, then follow the links.

**What this repo is.** Method and our own tooling only. There are no keys of any kind, no firmware, no Panasonic
binaries, no decrypted Panasonic source and no backend scripts that carry a key. You produce those yourself, on
hardware you own. The full step-by-step recipe (exact build configs, keys, checksums and deploy commands) is kept
privately and is not published.

**Ground rules that apply to every step.**
- Run this only on a player you own. A modified player blocks official updates until you flash stock firmware again.
- Before every flash: Setup → **Quick Start OFF**. One brick came from a flash with Quick Start on.
- Always keep a **known-good image with a higher version number** on a spare stick. That is the recovery net (step 1).
- The player's login shell is `sash`. It has no `;`, `|`, `$()` or quoting. Pipe your commands into busybox `ash`.
- Upload files as **base64 inside a script piped to `ash -s`**. Never send a binary on stdin to a remote command line
  that contains quotes: `sash` can't parse the quotes and then reads the binary as commands. This once left the player
  unreachable until a power cycle.
- Do one thing at a time against the player. It is busy with its own UI and gets sluggish.

---

## 1. Region-free firmware that boots, plus a root shell

**What.** Decrypt Panasonic's `.FRM` update file, patch it, repack it and flash it from a USB stick.

**Why it works.** The `.FRM` is encrypted, but not signed against changes. The key for this player family is already
public in the upstream [`pana-fw`](https://github.com/WeebDataHoarder/pana-fw) tool, which also has the community
region-free preset. So a repacked image flashes and boots. The real win of the first flash is not region-free: it is
proof that your own firmware boots at all.

**How.**
- Build on stock 1.82: the preset's binary patches only apply to that version.
- Add a static ARM `busybox` and a small `startrc` hook that supervises `busybox telnetd` on port 23
  ([`firmware-recipes/`](../firmware-recipes/)). The player never mounts `devpts`, so mount it first or telnet opens
  and gives no shell.
- Bump the image's version number on every build, so the player sees a clean upgrade.
- Stick: MBR partition table, one FAT32 partition of 256 MB to 2 GB, file renamed `PANAEUSB.FRM`. Remove the stick
  after FINISH.
- **Recovery that works:** if a firmware boots but then crashes, hot-plug a higher-version known-good image into the
  running player when the front display shows "Play". The update mode does not run the broken userland.

**Docs.** [METHOD.md](METHOD.md) step 1, [README.md](../README.md) "Reproduce on your own device".

## 2. Talk to the shell, and copy files off the player

- [`scripts/sh820.py`](../scripts/sh820.py) answers the telnet negotiation and hops into busybox `sh`.
- Run `busybox --install -s` into a tmpfs directory first: applets are not on PATH.
- To copy files off, serve a tmpfs directory with busybox `httpd` and fetch it from the PC.

**Docs.** [METHOD.md](METHOD.md) step 2.

## 3. Recover the UI's JavaScript source

**What.** The on-screen UI ("RUI") runs in Panasonic's WebKit + V8 engine. Its `.js` modules are encrypted a second
time, separately from the firmware. The engine normally runs prebuilt bytecode caches, so it never decrypts at run time.

**How.**
1. Build firmware that deletes the `.js.cache` files that have a `.js` next to them. The engine must then decrypt each
   module as it loads.
2. Add an `LD_PRELOAD` shim ([`src/libjshook.c`](../src/libjshook.c)) that logs the key and IV passed to OpenSSL's
   decrypt calls. It only arms inside the UI engine process, so a global preload is safe.
3. Boot, open every menu, pull the log, and decrypt the modules on the PC.
4. Then do it offline: the per-file key is picked from a small table in the engine binary by a hash of the file name.
   With that, any module can be decrypted, edited and re-encrypted on the PC, and **new** modules can be created that
   the stock engine accepts. [`scripts/ruicrypt.py`](../scripts/ruicrypt.py) handles the cipher, including the short
   tail at the end of each file. [`ghidra_scripts/`](../ghidra_scripts/) are the headless scripts used to find the code.

**Docs.** [METHOD.md](METHOD.md) steps 3-5, [CRYPTO.md](CRYPTO.md).

## 4. SSH and a service supervisor, done safely

**What.** Key-only SSH (a static dropbear) and a supervisor, with telnet kept as an independent failsafe.

**Lessons that cost a brick each.**
- Any script the firmware runs with `#!/bin/sh` runs under `sash`. A supervised service script using `[` or `||` failed
  instantly, was restarted thousands of times and ran the player out of memory. Run scripts with busybox `sh`,
  cap the process count, rate-limit restarts, and keep a "last boot didn't finish" marker that drops to a safe mode.
- An extra busybox copy only runs its applets if its file name is literally `busybox`.
- Static-PIE binaries don't start on this kernel. Build static, non-PIE.
- The SSH server refuses keys if the home directory is group- or world-writable.

**Docs.** [HARDENING.md](HARDENING.md) §1-2.

## 5. A recoverable platform and the live-edit loop (no more reflashing)

**What.** The image becomes a safe loader. Experimental code lives in the writable config area and is loaded at boot.

**How.**
- Boot order: GPU setting, then the safety decisions (a `UB820_SAFE` file on a stick, or an auto-rollback marker),
  then the UI overlay (time-bounded), then SSH, then user tweaks (last, time-bounded), then a UI health check. A failed
  health check leaves the marker, and the next boot skips the experimental parts. A panel row arms a one-shot
  "Boot Without Patches".
- Live-edit loop: copy the engine's library folder to tmpfs, drop your re-encrypted modules in, **remove** (never
  empty) their `.js.cache`, and bind-mount the copy over the original.
- Setting the GPU's power policy to `always_on` made the UI noticeably snappier.

**Docs.** [HARDENING.md](HARDENING.md), [UI-ARCHITECTURE.md](UI-ARCHITECTURE.md).

## 6. The on-screen admin panel

**What.** A remote combo on the home menu (Up Up Down Down Up Down) opens our own panel: status, service switches,
and later the media library, Wi-Fi region and disc region rows.

**How.** It is a real UI view of our own, encrypted with the engine's scheme. The backend is a localhost-only CGI;
state changes need POST plus a per-device token. Replies come back as encrypted modules that the view loads, written on
the device by [`src/aesrui.c`](../src/aesrui.c). Closing the panel replays the native exit sequence. Each new build is
tested on the PC first against a node mock of the engine, and the previous version is backed up to the PC before
deploying (never to the player's small config partition).

**Docs.** [ADMIN-PANEL.md](ADMIN-PANEL.md), [UI-ARCHITECTURE.md](UI-ARCHITECTURE.md), [SCREENSHOTS.md](SCREENSHOTS.md).

## 7. Network Services page and LAN control

**What.** The dead "Network Services" portal tile shows our own launcher page instead. The player can also be driven
over the LAN through Panasonic's own remote-control API, once Setup → Voice Control is on.

**Docs and files.** [NETWORK-SERVICES.md](NETWORK-SERVICES.md), [`tools/ns-redirect.sh`](../tools/ns-redirect.sh),
[`examples/home-screen.example.js`](../examples/home-screen.example.js),
[`examples/launch-helper.sh`](../examples/launch-helper.sh).

## 8. Run your own compiled code on the player

**What.** Native ARM programs that call Panasonic's closed libraries, read and write the 4K on-screen plane, and drive
the hardware video decoder.

**Key points.**
- Cross-compile with `zig cc -target arm-linux-gnueabihf.2.20` (hard-float, glibc 2.20): it matches the device.
- Programs that reference libc's `stdout`/`stderr` data symbols crash at load on the device's old loader. Log with
  `write(2)`.
- Call vendor functions with `dlopen`/`dlsym`, taking the signature from a stock program's call site.
- Every `AVIO_UP_Open` needs its `AVIO_UP_Close`, or the screen goes black.
- First result: an on-screen clock drawn into the UI plane.

**Docs and files.** [NATIVE-ACCESS.md](NATIVE-ACCESS.md), [OVERLAY-AND-CLOCK.md](OVERLAY-AND-CLOCK.md),
[VCAV-API.md](VCAV-API.md), [`examples/native/`](../examples/native/), [`examples/hbclock/`](../examples/hbclock/),
[decoded-frame-format-open-question.md](decoded-frame-format-open-question.md),
[native-player-plan.md](native-player-plan.md) (historical).

## 9. Our own media player, library and music

**What.** Files play on the stock hardware decoder: an on-device ffmpeg feeds MPEG-TS to Panasonic's decode server.
4K HDR, lossless audio bitstream, subtitles, a TV library inside the admin panel, a home-screen "Media" tile, a LAN web
remote, NAS shares over NFS or SMB, and a music player.

**Docs and files.** [NATIVE-PLAYER.md](NATIVE-PLAYER.md), [NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md),
[HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md), [MUSIC-PLAYER.md](MUSIC-PLAYER.md),
[SUPPORTED-FORMATS.md](SUPPORTED-FORMATS.md), [`examples/player/`](../examples/player/). The patched Panasonic
decode-server variants used for lossless audio are not published.

## 10. Load it all at boot, without a flash

**What.** The player's tools live in the internal work area with a manifest of checksums. A small loader checks each
file and links it into place at boot, then starts the web remote, mounts the USB stick and the NAS, and starts the
Wi-Fi and region helpers. Links instead of copies keep RAM free for Panasonic's own apps.

**Lessons.** Don't change the kernel console log level (a quieter console exposed a stock decoder race and broke
Prime Video). Don't write big traces to tmpfs while testing apps. Keep backups off the player's config partition.

**Docs and files.** [NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md) §12-13, [DIAGNOSTICS.md](DIAGNOSTICS.md),
[`examples/player/ub820boot.sh`](../examples/player/ub820boot.sh),
[`examples/player/devdeploy.sh`](../examples/player/devdeploy.sh), [`examples/diag/`](../examples/diag/README.md).

## 11. Bake a fallback copy into the firmware

A later image carries a read-only copy of the tested player and a detached boot hook. The work-area copy wins when it
exists, so updates still need no flash. Image build configs are not published; the boot order is in
[FIRMWARE-MAP.md](FIRMWARE-MAP.md).

## 12. Wi-Fi that stays on 5 GHz

The Wi-Fi chip never roams and could stick to a far 2.4 GHz access point. A small daemon moves it to the best 5 GHz
access point of the same network when the player is idle
([`examples/player/wifisteer.c`](../examples/player/wifisteer.c)). The regulatory-domain work is not published.

## 13. What a full custom firmware would have to keep

An inventory of every program in the stock image (keep / replaceable / unknown), why the kernel must stay, and where the
secure world sits. [FIRMWARE-MAP.md](FIRMWARE-MAP.md).

## 14. Disc region (2026-12-03 to 2026-12-12)

**What the community patch really does.** It does not remove the region check. It opens Panasonic's own hidden region
service to a short IR remote combo: **OPTION three times, then the DVD digit (1-8), then the Blu-ray digit (1 = A,
2 = B, 3 = C)**. Both disc players read the region at every disc start.

**What we added, in order.**
1. **Read the region** the same way the disc players do ([`examples/player/ub820region.c`](../examples/player/ub820region.c)),
   shown on a panel row.
2. **Change it from the panel**, sending exactly what the remote combo sends, then restarting as the combo does.
3. **Blu-ray override without touching the drive**: a RAM copy of the disc player tells each Blu-ray a chosen region.
   Nothing is written, so there is no change limit. "All regions at once" doesn't work, because discs test for one exact
   value ([`examples/player/bdregion.sh`](../examples/player/bdregion.sh); disc programs can be read with
   [`scripts/mobjdump.py`](../scripts/mobjdump.py)).
4. **Auto**: each Blu-ray's own region check is run as A, B and C, and the disc gets the region that passes
   ([`examples/player/bdauto.c`](../examples/player/bdauto.c)). A launcher in front of the disc player broke disc
   swaps, so the loader renames one library inside the RAM copy instead.
5. **DVD**: the region is a small record kept by the player's kernel with no change counter. Whether the drive itself
   refuses wrong-region copy-protected DVDs is still to be tested.

**Docs.** [ADMIN-PANEL.md](ADMIN-PANEL.md) (Disc Region and Blu-ray Region sections), [IDEAS.md](IDEAS.md) "Region",
[CHANGELOG.md](../CHANGELOG.md) 2026-12-12.

---

## Where to look next

- What changed, by date: [CHANGELOG.md](../CHANGELOG.md).
- Open items and ideas not yet started: the "Open" sections of each doc, and [IDEAS.md](IDEAS.md).
- Upstream firmware tooling and the region-free preset: [`pana-fw`](https://github.com/WeebDataHoarder/pana-fw).
