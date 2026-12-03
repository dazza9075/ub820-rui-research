# Memory, console log level and kernel diagnostics (2026-11-30)

What running our own media player next to Panasonic's apps costs in memory, why Prime Video crashed while our boot
bundle was loaded, and the tools used to find out. PC-side tools: [`examples/diag/`](../examples/diag/). Boot loader:
`examples/player/ub820boot.sh`.

**Tags:** [M] = measured on the device, [C] = confirmed in code or config, [I] = inferred.

## 1. Memory footprint

- **/tmp is tmpfs and there is no swap,** so whatever sits there is pinned in RAM [M].
  - Stock: 24 MB (a CJK font of 18 MB and the UI's script overlay of 4 MB).
  - With our bundle copied in: 47 MB. Ours was about 23 MB: ffmpeg 4.8, the subtitle extractor 3.9, the music ffmpeg
    3.0, smbfs 2.0, the music index and cover thumbnails about 5.5, and the rest.
- **The Netflix app is preloaded** by the app manager about 2 minutes after boot, as a low-priority background
  process holding 55-74 MB RSS [M].
  - **Turned off (2026-12-01).** `netlauncher` accepts a "suspend disable" message (func 0x2214) from the app manager.
    `examples/player/netlctl.c` sends that same message through libev, and the hidden Netflix exits; nothing is
    written to settings. It only acts when Netflix runs **hidden**, i.e. `/tmp/netl_nf_hidden` is newer than
    `/tmp/netl_nf_running`, so a Netflix you are watching is never touched. `netlwatch.sh` (started by `ub820boot.sh`)
    repeats it after boot and after each power-on, because the app manager re-enables the preload then.
  - Result: about +73 MB available at idle [M]. The NETFLIX button still works; Netflix just cold-starts.
  - Keep the preload: `touch /conf/ub820.netflix_preload`.
- **Fix: link, don't copy.** `ub820boot.sh` now symlinks `/tmp/X` to the bundle in `/work` (jffs2) after an md5 check.
  Code run from flash is page cache, which the kernel can drop when an app needs memory.
  - /tmp went from 47 MB to 24.6 MB, with 309 MB MemAvailable at idle [M].
  - Pushes during development write `X.new` and `mv` it over the link, so they replace the link with a RAM copy and
    never write through to flash.
  - Back to copies: `touch /conf/ub820media.copy`.
- **The read-ahead buffer (ub820buf, 96 MB) exists only while a film plays,** and it shrinks itself when MemAvailable
  drops below 128 MB (see [NATIVE-PLAYER.md](NATIVE-PLAYER.md)).
- **The music library scan** no longer runs at boot, pauses while a disc, a streaming app or a stock video plays, and
  does no whole-file reads (see [MUSIC-PLAYER.md](MUSIC-PLAYER.md)).

## 2. The Prime Video crash: the console log level, not memory

- **First A/B [M]:** with our bundle loaded, Prime Video logged in but every title failed to start, and its engine
  dropped caches 79 times in about 4 minutes (its low-memory mode). On a stock boot it played. That pointed at memory,
  and the fixes in §1 followed.
- **With the footprint fixed and the scan paused, Prime still crashed at every play [M].** The kernel logged
  `[avccdd] Dd_Open: ERR: busy: dd_id=9 block=5` right after Prime's own check and close of that decoder. On a stock
  boot the same check and close were followed by a clean open.
- **The difference was `/proc/sys/kernel/printk`.** Our boot had set `1 4 1 7` to keep the serial console quiet; stock
  is `7 4 1 7`.
  - At level 7, every error-level avccdd line goes out on the 115200-baud UART and costs about 9 ms. The timestamps
    of consecutive lines are ~9 ms apart.
  - Prime's `vcavsrv` releases one decoder and opens the video decoder back to back. The UART delay of its own error
    messages lets the release finish first [I].
- **Live A/B on one boot [M]:** level 1 gave "busy" and the crash; setting it back to 7 gave a clean open, and Prime
  played.
- **Result:** the boot loader no longer touches printk. **Rule:** keep the console at the stock level. A quieter
  console exposes a decoder race in Panasonic's own code.
- The red herring: `Dd_Open: ERR: busy: dd_id=9 block=5` at Prime's *launch* also happens on stock and is harmless.

## 3. Serial-console spam from musl tools (fixed)

- Our zig/musl-built tools (ffmpeg and its demux thread) call syscall 403 (`clock_gettime64`) first. The 4.4 arm64
  compat layer lacks it, returns ENOSYS, and musl falls back to the old call [C].
- With `debug.exception-trace = 1` (the default) and console level 7, each failed call is reported with a full
  register dump (~17 lines, ~1 KB) on the 115200-baud UART: about 90 ms of serial output per dump, up to 10 per 5 s.
  The UART console driver holds a spinlock with interrupts off for each line [C].
- That is up to ~0.9 s of serial printing per 5 s on one core during every film. It could cause stutter and is a
  plausible contributor to a freeze seen once during a 4K film. **Not proven to be the cause.**
- **Fix:** `echo 0 > /proc/sys/debug/exception-trace` at every boot (`ub820boot.sh`). The failed syscall itself is
  cheap, and musl's fallback is unchanged. This is a different path from the printk level in §2 and stays.

## 4. Kernel facts relevant to debugging [M][C]

- The kernel log is 16 KB (`CONFIG_LOG_BUF_SHIFT=14`, about 420 lines). There is no pstore and no crash log; a burst
  overwrites the buffer in seconds, and a power cycle loses it.
- Present: MAGIC_SYSRQ, the lockup and hung-task detectors, KALLSYMS_ALL, DEBUG_FS, PROC_KCORE, PERF_EVENTS.
  Absent: STACKTRACE (no `/proc/PID/stack`), FTRACE, NETPOLL/NETCONSOLE, NETFILTER, DYNAMIC_DEBUG. netconsole is
  therefore impossible (NETPOLL is a bool and can't come as a module).
- `panic_on_oops=0`, `panic=0` and no watchdog: a kernel hang needs a manual power cycle.
- **The idle load average of ~12 is not CPU work.** Exactly 12 Panasonic kernel threads sleep uninterruptibly, and
  SysRq-W shows them waiting for events. Idle CPU: mocserver uses about 10 % of one core.
- **Modules work.** A module built against Panasonic's published kernel source (Linux 4.4.8, arm64, with the device's
  `/proc/config.gz`) loads on the running player; nothing is flashed, and a reboot removes it. An ioctl tracer built this
  way (it hooks the 32-bit ioctl syscall slot and logs calls from chosen processes) was used to compare the stock players with ours (stock-vs-ours traces of film starts and music
  playback). Its source is not published here.

## 5. Tools (PC side)

[`examples/diag/`](../examples/diag/README.md):

- `ub820klog.sh` streams `/dev/kmsg` to the PC, so the lines before a freeze survive.
- `kdiag.sh` gives read-only SysRq reports (blocked tasks, memory, timers) and thread, CPU and IRQ views.
- `ub820watch.sh` writes a health line every 10 s: load, memory and play state.

An older watcher diffed `dmesg | wc -l`. Once the 16 KB buffer was full the count stayed constant, so it never logged
a new message. That approach was dropped.

**Rules learned:**

- Don't run heavy commands on the player while a film plays. A recursive grep over the firmware during a 4K film
  coincided with the one freeze.
- Never write traces into the player's `/tmp`. A tracer that did so starved YouTube, left the decoder library stale,
  and the next app's `vcavsrv` crashed until a reboot.
