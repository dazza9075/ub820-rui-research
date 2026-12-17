# noautoplay: no disc autoplay on insert or at power-on

Panasonic UniPhier Blu-ray players (DP-UB820/UB824, UB420/UB424, UB9000/UB9004: one firmware family) start a
disc by themselves: when it is put in, and at power-on with a disc in the tray. With `noautoplay off` the player
reads the disc and **stays on the Home Menu**. The disc starts when you pick it there, as usual.

Tested on a DP-UB820 (firmware 1.82 base), Blu-ray: insert and power-on from standby both stay on the Home Menu, and
starting from the Home Menu plays normally. A cold boot with a disc in needs an early hook or a patched file (see
Limitation below). DVD and CD: not tested yet (the same code path is skipped for every disc
type, so they should behave the same).

## How it works

The decision is not made by the Blu-ray engine but by the media manager, `apl_medm`, which runs all the time. It
asks the app manager to start the disc (request 53, function 5005) from two places:

| place | what it looks like | patch |
|---|---|---|
| disc-in event (event 4000) | `cmp r0,#0; beq EXIT; cmp.w rN,#0xfa0; beq AUTOSTART` near the top of the handler | point the second `beq` at `EXIT` (`movs r0,#0; pop {..,pc}`), the target of the `beq` just before it |
| disc present at power-on | `movs rA,#0x35; movw rB,#0x138d` (request 53, function 5005) | `movs rA,#0`: the caller then sends nothing |

Each patch is one byte. Starting a disc from the Home Menu uses a different request (18000) and is not touched.

The tool looks both places up **by byte pattern**, not by address, so it also works on other firmware versions
that compiled to the same instruction shapes. It changes nothing unless each pattern matches exactly once and the
current bytes are exactly the stock or the patched form.

## Use (root shell on the player)

    ./noautoplay status        autoplay=on (stock) | off | mixed, plus both addresses
    ./noautoplay off           block autoplay in the running apl_medm
    ./noautoplay on            restore stock autoplay

`off`/`on` write the byte into the running process through `/proc/<pid>/mem`, the way a debugger sets a
breakpoint: no restart, nothing written to flash, and a reboot undoes it. `apl_medm` keeps running through standby,
so after one `noautoplay off` both insert and power-on from standby stay blocked until the next reboot.

### Limitation: a cold boot with a disc in the tray

After a full restart (reboot, power cut, mains off), `apl_medm` sends its start request **about 13 to 16 seconds
after boot** (measured on a DP-UB820). A live patch only helps if it lands before that, so `noautoplay off` must run
from a hook that starts right after `apl_medm` appears. On our player every hook that runs from writable storage
comes later (16 s and after), so a cold boot with a disc already in still autostarts. Insert and standby are fine.

Two ways to cover the cold boot too:

- **Patch the file in your firmware image** (`noautoplay patch`, below). No race at all. The catch: with a patched
  file, `noautoplay on` cannot restore stock at run time (it does not know the original byte); reflash or rebuild.
- **An early init hook** that polls for `apl_medm` (every ~50 ms) and runs `noautoplay off` the moment it has a pid.

For a firmware image instead:

    ./noautoplay scan apl_medm             show both patch points (file offsets, current/stock/patched bytes)
    ./noautoplay patch apl_medm out        write a copy with autoplay blocked

`scan` and `patch` also run on a PC (build `noautoplay.c` for the host; the file format is the same).

If it prints `patch points not found uniquely`, your `apl_medm` was compiled differently. Nothing was changed. The
table above says what to look for by hand (for example in Ghidra: the function that compares its event argument
with 4000, and the function that returns 0x35/0x138d through two pointers).

Exit codes: 0 ok, 2 usage, 3 apl_medm not running, 4 pattern not found / not unique / unexpected bytes, 5 I/O error.

## Verify

    sha256sum -c SHA256SUMS

The binary is a reproducible build of `noautoplay.c` with zig 0.17.1:

    zig cc -target arm-linux-gnueabihf.2.20 -O1 -s noautoplay.c -o noautoplay
