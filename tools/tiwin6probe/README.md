# tiwin6probe

A small diagnostic for Panasonic UniPhier PXs3 Blu-ray players (tested on a DP-UB820).
It calls `TiOpenDisplay(6)` from the player's own `libtiwin` exactly as the external
BD subtitle code (`esl_tst_PreDisplay`) does. It also logs every `open`, `ioctl`, `mmap`
and `connect` the library makes, with the return value and errno.

Use it when the player's log shows `[ESL] ... TiOpenDisplay err` and BD external
subtitles never appear. The library's own open and ioctl failure paths print nothing,
and this shows which step fails.

Version 2 also:

- prints `TiGetDblbufFlag()` (it picks which memory region backs each display id),
- dumps `UCDD_Get_MemInfo()` for every region libtiwin maps display ids to
  (plane 6 is region `0x127` in single-buffer mode, `0x12e` in double-buffer mode).
  `type=1` means the region is reserved. `type=3` with size 0 means it is not, and
  libtiwin then gives up on that plane without printing anything,
- turns on libtiwin's own debug output (`TiSetDebugPrint`) before the open.

What it does and does not do:

- It loads the settings file you give it (normally the media manager's environment),
  loads `libtiwin.so.0`, queries the memory regions (read-only), calls `TiOpenDisplay(6)`,
  prints the result, then calls `TiCloseDisplay` and exits.
- It draws nothing, writes no files and changes no settings.
- The device opens in the log (`/dev/fb6`, `/dev/exmem` and so on) are made by the
  player's library. They are the same calls the subtitle code makes at every disc start.
- It needs root (the framebuffer devices are root-only).

## Verify

`SHA256SUMS` covers the binary and the source:

    sha256sum -c SHA256SUMS

The binary is a reproducible build of `tiwin6probe.c`. With zig 0.17.1:

    zig cc -target arm-linux-gnueabihf.2.20 -O1 -s -Wl,--export-dynamic tiwin6probe.c -o tiwin6probe -ldl

That gives a byte-identical file, so you can build it yourself instead of trusting the
binary.

## Run

Copy it to the player (USB stick, or `/tmp` with `chmod 755` if the stick is mounted
noexec). Then, with nothing playing, run this as one line:

    LD_LIBRARY_PATH=$(tr '\0' '\n' < /proc/$(pidof apl_medm)/environ | grep '^LD_LIBRARY_PATH=' | cut -d= -f2-) ./tiwin6probe /proc/$(pidof apl_medm)/environ 6

The first part gives it the player's library path. Without it, `dlopen` fails on
`libucdd.so`. The file argument applies the same environment the player runs with.

## Expected output (DP-UB820, idle)

    [t6] tiwin6probe
    [t6] env vars applied: 350
    [t6] TiGetDblbufFlag() = -1
    [t6] meminfo region 0x000000bd rc=0 type=1 size=0x001fa400 addr=0x62fc8000 raw: ...
    ...
    [t6] meminfo region 0x00000127 rc=0 type=1 size=0x007e9000 addr=0x617fc000 raw: ...
    [t6] meminfo region 0x0000012e rc=0 type=1 size=0x00800000 addr=0x7d3dd000 raw: ...
    ...
    [t6] libtiwin debug output on
    [t6] TiOpenDisplay(6) ...
      open("/dev/pie", 0x00000002) = 4
      open("/dev/exmem", 0x00000002) = 5
      open("/dev/fb6", 0x00000002) = 6
      ioctl(fd=3, 0xc020a917) = 0
      ioctl(fd=6, 0x00004613) = 0
      ioctl(fd=6, 0x00004602) = 0
      ioctl(fd=6, 0x00004600) = 0
      mmap(len=0x00870000, prot=3, flags=0x60000011, fd=5, off=0xfd3dd000) = 0xfd3dd000
      ioctl(fd=3, 0x4004a91d) = 0
    [gwin] ti_set_dblbuf_flag() DoubleBuffer
    [t6] TiOpenDisplay(6) = 0x293e8590  OK
    [t6] closed

(`0xc020a917` is the `UCDD_Get_MemInfo` ioctl.)

If a line ends in `errno=...`, that step is where the open fails. If the open stops right
after the `0xc020a917` ioctl with no error, check the region lines: plane 6's region
(`0x12e` when `TiGetDblbufFlag()` is non-zero, otherwise `0x127`) showing `type=3` and size 0
means the firmware reserves no memory for that plane. If it ends `OK`, plane 6 can be
opened, and a subtitle failure depends on the player's state at disc start.
