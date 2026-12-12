# On-screen admin panel: how it was made to work (method)

Findings from building a custom on-screen admin panel (status + toggles) as a real RUI view on the
DP-UB820's `AjaxCeplay` engine. Method and specifications only. No keys, firmware or decrypted
source are included here. Run this only on hardware you own.

## Result

On the home menu, the remote sequence **Up Up Down Down Up Down** opens a panel. It shows live
status (IP, SSH, telnet, GPU power policy) and lets you toggle services. RETURN closes it back to
a working home menu. The panel can be opened and closed any number of times. Everything is
deployed as `/conf` data over a tmpfs overlay, so no reflash is needed to iterate.

## Getting data back from the backend

- The RUI `XMLHttpRequest` is a **JS shim over a native `http_request(obj)`**, not a browser XHR.
  `setRequestHeader` is a no-op. Requests **do reach** a localhost CGI (GET and POST bodies alike),
  but `responseText` comes back **empty** with status 422, regardless of Content-Type or
  Content-Length. `file://` reads through the shim also come back empty.
- What works: the backend writes its reply as a **`.js` module encrypted in the engine's own module
  format** into the overlay directory (deleting any stale `.js.cache`). The view then `load()`s it,
  the same path every engine module uses. The per-file key derivation is described in `CRYPTO.md`.
  A small static encryptor runs on the device (`src/aesrui.c`).
- Use **synchronous** requests from the view. Timers created while a view is being built never
  fire; timers created from key handlers do.

## Closing back to the home menu (the hard part)

- Switching to a view (`AceAppChange_OnChange` → `on_stage`) runs the outgoing view's stage-out
  hook, which tears the home menu (portal) down. Switching back does **not** redraw it, so you get
  a black screen.
- `System.stopAjaxApp` (what the disc app uses on RETURN) is **refused** for a view the native
  side did not launch.
- The fix came from **tracing what the native side does** when you leave Setup / Home Network /
  Network Services. Instrument the bootstrap's change function and lifecycle globals. The
  sequence is always:
  `onchange_before()` → `onchange(portalURL)` (→ `on_stage`) → `onstart()` → `onplay()`.
  `onstart`/`onplay` are shared globals that the portal's stage-in re-binds to its own
  start/redraw. Replaying that sequence on close restores a fully working home menu.
- A closed view's stage is cached (`keep_me`). A second `on_stage` reshows the dead stage
  without re-running its script, so call `discard_stage(viewURL)` before each reopen (from the
  portal, never from inside the view being discarded).

## Catching remote keys on the home menu

- Wrapping the global `onkeydown` from the bootstrap catches **nothing**: the portal receives
  keys on its **stage object's `key_hook`**, which the native side calls directly.
- The global `stages{}` map (used by the library's `discard_stage` wrapper) gives you the
  portal's stage object, so you can chain-wrap `stages[currentStage].key_hook`. Make it a pure
  pass-through that always calls the original and returns its result. Re-apply it after each
  stage change.
- Codes seen at the portal: Up 46, Down 47, Left 48, Right 49, OK 44, RETURN 45 (the same as the
  engine's `KEY_*` constants). **Number keys never reach the portal**; they are swallowed
  natively, so a numeric combo is impossible there. Up/Down are no-ops on the horizontal carousel,
  so a combo made only of them doesn't disturb the menu.
- The native engine also exports `set_system_key_hook`. It is unused here because its semantics
  are unknown.

## Safety design

- Backend: localhost-only CGI with a fixed command allowlist. State changes need POST plus a
  per-device token. The token reaches the view as an encrypted module that web content can't
  `load()`. The backend refuses to disable the last remote-access service.
- "Boot Without Patches" is **one-shot**. The init deletes the flag *before* skipping the
  experimental code, so a crash can't make it sticky. This is separate from the sticky
  auto-rollback marker, which is set when the UI fails its health check.
- The home menu's own item list lives in opaque engine bytecode (no readable strings). **Correction
  (2026-11-29):** no bytecode decoder is needed to change a carousel tile. Wrapping the global `require()`
  and then the item package's `getItemInfo(id)` from our `home.js` replaces one tile (Home Network → Media).
  See [NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md) §13.

## Media library in the panel (2026-11-28 to 2026-11-30)

The panel became the TV front end of the native media player ([NATIVE-PLAYER.md](NATIVE-PLAYER.md)). It uses the
same method as above: the view asks the localhost backend, and the backend answers with an encrypted module.

- **Entry points:** the home-screen "Media" tile, which replaces Home Network (see above), and a "Media: Video and
  Music" row in the panel. Both open a chooser with **Video Player** and **Music Player**.
- **Video Player:** the sources (USB and each NAS share), folders with an A-Z jump, an on-screen keyboard search over
  the whole library, up to 5 "Continue" rows with a resume-or-restart choice, "Reconnect NAS shares", and a lossless
  audio row. OK on a file starts the native player, which takes over the screen. On the HD route the panel is still
  there after the stop.
- **Music Player:** album-art grid, artists, album pages, now playing and queue ([MUSIC-PLAYER.md](MUSIC-PLAYER.md)).
  Cover images load from the web remote's port on 127.0.0.1.
- **Shared look:** breadcrumb header with position, colour-coded rows, a status line and a key-hint line. Colour keys:
  RED = now playing, GREEN = the other player, YELLOW = rescan. BLUE is avoided, because the home launcher also reacts
  to it and the next RETURN then closed the panel.
- **Backend:** the backend CGI only forwards allowlisted actions to `media.cgi` and `ub820music.sh` (`tv` / `tvctl`
  output). Only numeric index paths and fixed words are passed on, never file names. State changes need POST plus the
  per-device token, as before.
- **Wi-Fi Region row (2026-12-03):** LEFT/RIGHT choose GB, US, DE, JP or Default. OK saves the choice
  (`/conf/ub820.wifi_country`) and applies it live, but only when nothing plays; otherwise it applies when playback stops
  or at the next boot. GB uses the RAM regdb patch, because the driver's own table has no GB. DE and JP drop a link on
  channels 149-165. The web remote's Settings page has the same choice. TV-verified: GB → US → GB, live in the driver,
  and the 5 GHz link stayed up.
- **Disc Region row (2026-12-03, read-only):** shows the drive's DVD and BD region, for example "DVD 2   BD B".
  `examples/player/ub820region.c` makes the same read the disc players make at every disc start: `ioctl` 0x4008d102
  sub 3 on `/dev/dtvrec/rtsc/oda`. The reply is 36 words, so it needs a large buffer. It works with the tray empty, but not while the player is in standby. The
  backend skips the read while a disc plays and shows the last value instead. The remote combo also works: OPTION x3,
  then the DVD digit, then the BD digit (TV-verified 2026-12-12).
- **Disc Region change (2026-12-12):** on the same row, LEFT/RIGHT choose a preset: the DVD/BD pair of a real-world
  area (1/A USA and Canada, 2/B UK and Europe, 2/A Japan, 3/A SE Asia, 4/A Latin America, 4/B Australia, 5/B Africa,
  5/C Russia and India, 6/C China). The first OK arms it, the second sends it. The backend runs `ub820region set`,
  which sends exactly the two `ioctl`s the remote combo sends (0x4008d131 sub 19 `{dvd, 9+bd}`, then sub 20
  `{2, dvd}`), reads the region back, and restarts the player as the combo does. It refuses while a disc or our
  player is playing, in standby, or when nothing would change. Only one change per panel session.
- **Timers:** the music pages refresh on a 2 s timer while the library is being built. Timers created from key
  handlers fire; timers created while the view is being built don't (see above).
- **Pace remote keys sent over the LAN.** Keys sent 0.4 s apart were partly dropped, and an OK landed on the wrong row
  and turned SSH off. Send panel keys ≥ 1.3 s apart, and check the screen before any OK.

The panel's view script and its backend CGI are not in this repo, because the CGI carries a module key.

## Blu-ray Region override (2026-12-12)

A row under Disc Region: **Blu-ray Region  < Drive | A | B | C | Auto >**. LEFT/RIGHT choose, OK applies. With A, B or C, every
Blu-ray is told that region, whatever the drive is set to. **Nothing is written to the drive**, so there is no change
limit, and choosing Drive turns it off. DVDs are not affected (copy-protected DVDs are locked by the drive itself).

How it works: the disc player (`apl_bdv`, started for each disc) reads the drive's region once and hands it to the disc
as a number (A=1, B=2, C=4). `examples/player/bdregion.sh` makes a copy of the disc player in RAM with those three
numbers set to one value and bind-mounts it over the original; it refuses unless the original is the exact build it was
made for. Choosing a region while a Blu-ray plays waits until the disc is ejected. The choice survives restarts.

Why not "all regions at once": the discs check for one exact value. One test disc's program
(`scripts/mobjdump.py` disassembles a disc's `BDMV/MovieObject.bdmv`) reads: if region = A, stop; if region = B,
play; if region = C, stop. A disc that stops on a wrong region shows a black screen; others show their own warning.
TV-tested: a Region B disc that stopped on a black screen plays with the panel set to B, the drive still on A.

### Auto (2026-12-12)

**Auto** gives each Blu-ray the region it asks for. When the disc player asks for the region, the AUTO code
(`examples/player/bdauto.c`) reads the disc's own start-up program from the mounted disc and runs it three times, once
each as A, B and C. The one region that gets through to the film (or to the menu) is the answer; the others stop or jump
to the disc's warning screen. If it can't tell (Java-menu discs, discs with no region check), the drive's own region is
used. The row's note says: if a disc won't play, pick its region (A, B or C) by hand.

How it is loaded: as with A/B/C, the disc player runs from a patched copy in RAM. The copy has one library name changed
(`libsdl.so` to `/tmp/s.so`, same length), so it loads the AUTO code, which loads the real library and passes every call
through except the region read. A first attempt with a small launcher program in front of the disc player hung when a
disc was swapped, so it was dropped.

TV-tested with the drive set to A: a Region A disc and a Region B disc both play, including eject and re-insert, and
nothing is written to the drive. `bdautotest <BDMV folder>` (same source) prints the three runs and the decision for a
disc copied to a PC.

Behaviour note: after standby with a disc that was playing, the player loads the disc, stops at the Ultra HD Blu-ray
splash and waits for PLAY to resume. That is stock behaviour: it happens the same with the override off. The Disc Region
row's drive change was also TV-tested (preset 2B: the player restarted and the drive read DVD 2, BD B).

