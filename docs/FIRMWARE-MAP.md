# Firmware map: what a full custom firmware would have to keep

2026-12-04. An inventory of every program and library in stock firmware 1.82, sorted by whether a from-scratch
firmware could replace it. It answers one question: **if we mapped and reverse-engineered the whole player, could we
replace the firmware entirely?** This is not a near-term goal. The point is to write the answer down.

Method: unpack the stock 1.82 update file, classify each ELF file from its strings, imports, which other files link
it, and what the kernel config and device tree say. Then cross-check against a few light, read-only looks at the
running player (process list, open device nodes, loaded modules). No DRM code was examined beyond naming it, and no
keys were looked for.

## The short answer

Yes in part, no in whole. About three quarters of the files could in principle be ours. But the parts that must stay
include **Panasonic's kernel binary**, and the parts that stay expect the replaced parts to talk to them in
Panasonic's own protocols.

| Group | ELF files | What it is |
|---|---|---|
| Keep: DRM / secure | 43 | disc players, streaming DRM, the secure-world helpers |
| Keep: hardware / drivers | 57 | audio/video control daemons, HDMI, front panel, Wi-Fi, the GPU, the chips' boot loaders |
| Replaceable | 376 | the home/menu UI, the app manager, every Setup screen, Panasonic's own file/music/photo players, network and DLNA services, debug and factory tools |
| Unknown | 12 | mostly recorder leftovers that nothing uses (below) |
| **Total** | **488** | |

The catch inside "replaceable": about 100 of those libraries are linked by programs we would keep, so they would have
to come along anyway.

## Why the kernel has to stay

Most of the copy protection is **driver code compiled into Panasonic's kernel**, driving a hardware security engine
(called HSC in the firmware). That covers the disc formats (AACS, AACS2, BD+, CSS) and parts of HDCP, Widevine and
PlayReady. Panasonic's published GPL kernel source does not include those drivers, nor the closed drivers for the
video, display and recording hardware. So a custom firmware can **add** modules to the stock kernel (we already do,
[DIAGNOSTICS.md](DIAGNOSTICS.md)) but cannot **rebuild** it from source and keep disc playback.

## The secure world

* **It is running.** The boot parameter `optee=0` is the bootloader reporting that OP-TEE loaded successfully (0 = OK).
  Our older docs read it as "disabled"; that is corrected ([NATIVE-ACCESS.md](NATIVE-ACCESS.md)).
* **It is used for very little.** Proven users: the Widevine trusted application, and a boot-time call that hands
  the secure world a memory map and the device id. PlayReady runs in ordinary processes, and disc DRM is the kernel
  drivers above. A second trusted application exists whose owner we could not identify.
* **It is stored outside the update file,** in its own flash partition. The bootloader **verifies and decrypts** it
  before running it, unlike the main firmware, which is never checked. So it stays as it is.
* Decoded video from USB files and AACS discs sits in readable memory because those playback paths don't use secure
  video, not because the secure world is off. Streaming apps were not measured.

## What a replacement would have to imitate

Replacing the "replaceable" layer means re-implementing what the kept parts expect, not just drawing new screens:

1. **The app manager is the conductor.** The boot script hands over to it; it starts most daemons and every app, and
   the kept apps (disc player, Netflix, YouTube) are started and stopped through its event messages.
2. **Disc playback is steered from the app layer.** The disc player is started per disc session. **How the menus
   send it commands is not mapped yet**; this is the biggest gap.
3. **Netflix and YouTube** are launched by a network launcher that waits for HDMI and HDCP to be ready.
4. **The UI owns the main on-screen layer.** Other programs' graphics are kept off-screen by design. A new UI must
   become that owner or drive the display planes directly (our overlay uses a free plane,
   [OVERLAY-AND-CLOCK.md](OVERLAY-AND-CLOCK.md)).
5. **Settings live in Panasonic's EEPROM/settings store** and are read by the audio, video and HDMI daemons; a new
   Setup screen must write the same keys.
6. **The front-panel display** is run by a replaceable component; without it, something else must drive it.
7. **Audio/video format reporting** to the AV control daemon follows its own rules, which our player already follows
   ([HD-ROUTE-AND-24P.md](HD-ROUTE-AND-24P.md), [MUSIC-PLAYER.md](MUSIC-PLAYER.md)).
8. **Timing.** Prime Video only plays with the stock console log level, because the logging delay hides a race
   ([DIAGNOSTICS.md](DIAGNOSTICS.md)). Removing stock processes will likely expose similar hidden timing dependencies.

## The boot order

1. Mount the settings area; create the device files.
2. Load the video/audio drivers.
3. Load firmware into three chips: the video processor, the AV core, and the security engine.
4. Load the graphics drivers.
5. Start the core services: graphics, front panel, HDMI, audio/video control, the secure-world helper.
6. Set up the secure world.
7. Hand over to the app manager, which starts everything else (menus, USB, Wi-Fi, fan, the Netflix launcher, ...).

Three lines in Panasonic's boot script start programs that don't exist anywhere in the firmware. They fail
instantly and harmlessly; the script was evidently shared with Panasonic's recorders. They're on the list to tidy in
our next image.

## The 12 unknowns

Mostly leftovers from Panasonic's TV-recorder software, which this player is built on. **None of them run at idle.**

* **Nothing uses them, or only another unknown does (9):** a programme-guide server and its library, an audio
  editing server, a tiny client with no clues, an empty library, a "re-dubbing" library, a lock manager, a TV
  service-information library, and a TV signal-monitoring daemon.
* **In use (3):** two small libraries linked by the disc player and the display manager (must stay), and a 1.1 MB
  library that is probably the core of Panasonic's own file player (only needed if that player is kept).

Also unknown: one encrypted boot module, which flash partitions hold the secure-world OS and a few other areas, and
the owner of the second trusted application.
