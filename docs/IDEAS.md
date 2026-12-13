# Potential work

Ideas that are not started, or only researched. None of these are promises. Each says roughly where the work would
be: **UI** = the RUI JavaScript (editable and re-encryptable, [CRYPTO.md](CRYPTO.md)); **native** = ARM binaries,
which means binary patches or our own native code; **player** = our native media player
([NATIVE-PLAYER.md](NATIVE-PLAYER.md)).

Items marked *(community)* came from a forum discussion with the author of a UB820 firmware patcher (2026-12-03).

## Disc playback (native)

All of these live in the disc-playback code (`apl_bdv` and friends), which so far has only had the small region-free
patches. Its command queue and status flow were mapped on 2026-12-13 (static, untested).

| Idea | Notes |
|---|---|
| Real "PUO off" *(community)* | Allow every user operation the disc forbids, not just fast forward. Today skip is often blocked on BD; pressing Stop then Top Menu twice sometimes gets round it |
| Better resume *(community)* | Make resume work on more Blu-ray discs. **2026-12-13:** the "stops at the splash after standby" behaviour is the stock resume point (saved at standby, held until PLAY). Sending PLAY over the LAN remote after power-on, or a small patch, could make it continue by itself; untested |
| BD structure on DVD media *(community)* | The player plays AVCHD on DVD (V1 files) but refuses BD structure on DVD (V2 files). There is no technical reason for that |
| TrueHD without an AC-3 core on BD *(community)* | Not standard, but there's no reason it shouldn't work, at least as bitstream |
| Fast start *(community)* | Play the main title straight away (the longest title, or the first of several similar-length titles for series discs), like some older DVD players |
| Start at the main menu *(community)* | Skip the disc's First Play title and go straight to the main menu. Probably easier than fast start; First Play handling is visible in the code |
| MGVC on non-Japanese models *(community)* | Lower priority |

## Region

| Idea | Notes |
|---|---|
| Region menu instead of key combinations *(community)* | **UI + a small native helper. Researched 2026-12-03:** the community patch unlocks Panasonic's own hidden region service in `apl_mgr`; the remote combo is OPTION x3, then the DVD digit, then the BD digit. It writes the region to the drive subsystem with two `ioctl`s on `/dev/dtvrec/rtsc/oda`, and both disc players read it at every disc start. A read-only panel row now shows the region (2026-12-03, [ADMIN-PANEL.md](ADMIN-PANEL.md)). **TV-tested 2026-12-12:** the remote combo (OPTION x3, DVD digit, BD digit) changed BD region B to A, the player rebooted, and a Region A Blu-ray that had shown "INVALID REGION" then played. **Panel change built 2026-12-12** (the same two `ioctl`s, [ADMIN-PANEL.md](ADMIN-PANEL.md)). Next idea: no region changes at all, see "Automatic region" below |
| Automatic region (no changes) | **Blu-ray: built and TV-tested 2026-12-12 (manual A/B/C and Auto, [ADMIN-PANEL.md](ADMIN-PANEL.md)). DVD: no change counter found; next, test a Region 1 disc.** Earlier note: Blu-ray: the disc player asks the drive for the region once per disc and hands it to the disc as PSR20 (A=1, B=2, C=4). A RAM-only patched copy of the disc player (bind-mounted, like our other patches) could report "all regions" (7) or a value of our choosing, with no drive write and no change count. Discs that test their own bit should play; discs that compare for an exact value may not, so it needs testing. DVD is harder: CSS discs can be refused by the drive itself when its region doesn't match, which software can't override |

## Remote and background apps

| Idea | Notes |
|---|---|
| Netflix background preload off | **Done** 2026-12-01 on the test player (a small tool sends the app manager's own "suspend disable" message; nothing is written to settings). See [DIAGNOSTICS.md](DIAGNOSTICS.md) §1. Other apps preloading: not checked *(community)* |
| "Now playing" and power from Home Assistant / the panel | **Researched 2026-12-13 (static):** the built-in LAN remote has status queries (play state, counter) and separate power on/off commands. Untested |
| TV on / input switch from the panel | **Researched 2026-12-13 (static):** Panasonic's CEC service lets a local program wake the TV, switch its input or put it in standby. Untested |
| Disable or remap the NETFLIX button *(community)* | The 424/824 remote's button is easy to hit. The remote input path is known; the button's handling is not mapped yet |

## Our media player

| Idea | Notes |
|---|---|
| DLNA client *(community: Panasonic's DLNA player won't even play DD+ 640k, not even as bitstream)* | **player.** Browse a DLNA/UPnP server, then stream over HTTP into the same player. Gives DLNA without Panasonic's format limits. Today the player reads NFS/SMB shares directly |
| USB / network playback without Panasonic's limits *(community)* | Largely covered by our player (DD+, TrueHD/Atmos, DTS-HD MA, HEVC HDR from NAS and USB, [SUPPORTED-FORMATS.md](SUPPORTED-FORMATS.md)). Unlocking Panasonic's own player is not planned |
| 3D *(community)* | Side-by-side / top-and-bottom files should play now (TV set to 3D by hand). Blu-ray 3D (MVC) is decoded by the hardware for discs, but how the disc player feeds it and signals 3D over HDMI isn't mapped. 4K MV-HEVC is a different codec and not expected to work. Nobody here has a 3D TV to test with |
| Hi-res FLAC music output | **Done** 2026-12-03 ([MUSIC-PLAYER.md](MUSIC-PLAYER.md)); multichannel still open |

**External subtitles (noted 2026-12-12).** The stock UB820 already reads external `.srt`/`.sub`/`.txt` for **MKV**
files from USB (same folder, same name). For discs, the community project "UB820 Helper"
(https://github.com/troleqmaster816/ub820-external-subtitles, MIT) loads into RAM on stock firmware 1.82/1.85 from a
USB stick and draws `.srt`/`.sup` subtitles over Blu-ray playback. Not tried here: its hooks target stock binaries,
and this project's player runs modified firmware with its own patches. Ideas for us: `.srt` for any container in our
own media player; reading its disc-subtitle approach to see if it fits the admin panel.

