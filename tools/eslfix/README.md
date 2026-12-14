# eslfix: BD external subtitles on single-buffer models (DP-UB420)

Panasonic UniPhier PXs3 players can show an external `.srt` file over a Blu-ray film.
Put **`sub/sub.srt`** on a FAT32 USB stick, start the disc, and turn the external subtitle
item **on in the Option menu**. That item only appears when the player finds `sub/sub.srt`.

On the DP-UB420 (and probably other single-buffer models) this never works. The log shows
`[ESL] ... TiOpenDisplay err`, and the Option item does nothing. `libeslfix.so` works around the cause.

## The bug

`libtiwin` picks the memory region behind a display plane from one of two tables, chosen
by `TiGetDblbufFlag()`. That flag starts at -1 and is only set (from gserver) after the first
successful `TiOpenDisplay()` in a process. -1 selects the double-buffer table.

The subtitle code's first call is `TiOpenDisplay(6)`. On a single-buffer player, plane 6's
double-buffer region (`0x12e`) is not reserved, so the open fails and the real mode is never
learned. Its single-buffer region (`0x127`) is reserved and works. You can check this with
[`tiwin6probe`](../tiwin6probe/): `tiwin6probe <env> 6` fails, `tiwin6probe <env> 0 6` succeeds.

`libeslfix.so` interposes `TiOpenDisplay`. If the flag is still -1 and the id is not 0, it
opens and closes display 0 once, which sets the flag, then makes the real call. On a
double-buffer player the flag ends up the same as it would have, so nothing changes.

## Status

- **DP-UB820 (double-buffer):** installed and tested with a disc. The disc plays normally, plane 6 opens,
  and `sub/sub.srt` text is drawn over the film.
- **DP-UB420 (single-buffer):** the failing step is shown fixed by `tiwin6probe <env> 0 6`. Whether
  the subtitle text then draws has **not** been tested yet.

## Install (lasts until reboot)

Root shell, no disc playing, from the folder that holds these files:

    /bin/busybox sh eslfix-install.sh

It copies the library to `/tmp/eslfix`, and bind-mounts the real `apl_meda_bdplay` there
under the same name. It then bind-mounts a three-line wrapper over `apl_meda_bdplay` that starts
the real binary with `LD_PRELOAD=/tmp/eslfix/libeslfix.so`. Nothing on flash is changed.
Each disc start logs to `/tmp/eslfix.log`:

    [eslfix] first open of id 6, dblbuf flag=-1
    [eslfix] pre-open display 0: 1 ok
    [eslfix] dblbuf flag now 1          (0 on a single-buffer player)
    [eslfix] TiOpenDisplay(6) ok

Remove it with `/bin/busybox sh eslfix-uninstall.sh` (no disc playing), or reboot.

## Using it

1. FAT32 stick. Folder `sub`, file `sub.srt`, both lower case.
   - The file must really be renamed on the stick. On Linux, eject the stick before pulling it out,
     or the rename may never be written.
   - Tested with UTF-8 without a byte-order mark. A BOM is untested.
2. Plug the stick in and start the disc.
3. Option menu: switch the external subtitles item on. Timing follows the `.srt` timestamps.

## Verify

    sha256sum -c SHA256SUMS

`libeslfix.so` is a reproducible build of `eslfix.c` with zig 0.17.1:

    zig cc -target arm-linux-gnueabihf.2.20 -O1 -s -shared -fPIC eslfix.c -o libeslfix.so -ldl
