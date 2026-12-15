# eslfix: BD external subtitles on single-buffer models (DP-UB420/UB424)

Panasonic UniPhier PXs3 players can show an external `.srt` file over a Blu-ray film.
Put **`sub/sub.srt`** on a FAT32 USB stick, start the disc, and turn the external subtitle
item **on in the Option menu**. That item only appears when the player finds `sub/sub.srt`.

On the DP-UB420 (and probably other single-buffer models) this never works, for two separate
reasons. `libeslfix.so` (version 2) works around both.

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

## The second bug: no text buffer (version 2)

With plane 6 fixed, the subtitle code next maps memory region **`0x333`**, its 1498x408 ARGB text
buffer. The log then shows `ESL_Open: esl_tst_PreDisplay():ERR esl_ret[5]` if the region is missing.
On a DP-UB820 it is an 8 MB reserved block. On a DP-UB420 it is **not reserved at all**
([`ucddscan`](../ucddscan/) shows `0x333 type=3 size=0x0`).

Version 2 can lend the subtitle code a different reserved region of at least 2.4 MB (the "donor").
It interposes `UCDD_Get_MemInfo`, `UCDD_Map_Mem` and `UCDD_Unmap_Mem` and rewrites only id `0x333`,
and only when `0x333` is not reserved. Nothing else in the player uses `0x333`. Every other id
passes through unchanged.

**The donor must be a region nothing else uses during Blu-ray playback**, or the subtitle text and
its real owner would overwrite each other. Pick it with [`ucddwatch`](../ucddwatch/) on your own
player, during Blu-ray playback. Do not guess.

## Status

- **DP-UB820 (double-buffer):** installed and tested with a disc. The disc plays normally, plane 6 opens,
  and `sub/sub.srt` text is drawn over the film.
- **DP-UB820, donor test:** with the swap forced to region `0x331` (`force 331`), the text is drawn into
  `0x331` and shown over the film. The swapped-buffer method works.
- **DP-UB420 / DP-UB424 (single-buffer):** confirmed working with `eslfix-install.sh 331`. `ucddwatch`
  showed `0x331`, `0x25d` and `0x330` unchanged for two minutes of Blu-ray playback. With the donor in
  place the log shows `dblbuf flag now 0`, `TiOpenDisplay(6) ok`, `region 0x333 -> donor 0x331`, and
  `ESL_Open` without the `esl_ret[5]` error, and the `sub/sub.srt` text is shown over the film.

## Install (lasts until reboot)

Root shell, no disc playing, from the folder that holds these files:

    /bin/busybox sh eslfix-install.sh            plane 6 fix only
    /bin/busybox sh eslfix-install.sh 331        also lend region 0x331 to the subtitle code,
                                                 only if 0x333 is not reserved
    /bin/busybox sh eslfix-install.sh force 331  always swap (testing on a model that has 0x333)

Use a donor id only after `ucddwatch` has shown it idle on your player.

It copies the library to `/tmp/eslfix`, and bind-mounts the real `apl_meda_bdplay` there
under the same name. It then bind-mounts a three-line wrapper over `apl_meda_bdplay` that starts
the real binary with `LD_PRELOAD=/tmp/eslfix/libeslfix.so`. Nothing on flash is changed.
Each disc start logs to `/tmp/eslfix.log`:

    [eslfix] first open of id 6, dblbuf flag=-1
    [eslfix] pre-open display 0: 1 ok
    [eslfix] dblbuf flag now 1          (0 on a single-buffer player)
    [eslfix] TiOpenDisplay(6) ok

and, with a donor:

    [eslfix] region 0x333: rc 0x0, type 0x3, size 0x0
    [eslfix] region 0x333 -> donor 0x331, size 0x7e9000, addr 0x...
    [eslfix] UCDD_Map_Mem(0x333 as 0x331) = 0x0
    [eslfix] UCDD_Get_MemInfo(0x333 as 0x331) = 0x0, type 0x1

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
