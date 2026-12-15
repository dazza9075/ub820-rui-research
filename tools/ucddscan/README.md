# ucddscan

A read-only list of the reserved memory regions on Panasonic UniPhier PXs3 Blu-ray players
(tested on a DP-UB820).

The player reserves fixed blocks of memory for video, OSD and graphics buffers, each with a
region id. Its libraries look them up with `UCDD_Get_MemInfo()` from `libucdd.so`. This tool
calls that same function for every id and prints the answer. Use it to compare models, for
example to see whether a model reserves the buffer a feature needs.

Output, one line per region id:

- `type=0` or `type=1`: reserved. The size and physical address are shown.
- `type=2`: a different kind of entry (small, no fixed address).
- `type=3 size=0x0`: not reserved on this model.
- `rc=-1`: not a valid id. `libucdd` also prints its own `[ucd] Get_MemInfo: ERR: invalid` line.
  The scan stops after 8 of these in a row.

Example from a DP-UB820: `0x333 type=1 size=0x7e9000 addr=0x5e98c000` (an 8 MB, 1920x1080x4
buffer, used by the BD external subtitle code).

What it does and does not do:

- It loads `libucdd.so` and asks for each region's info. That is an information query to the
  kernel driver.
- It maps no memory, opens no display, writes no files and changes no settings.
- It needs root.

## Verify

`SHA256SUMS` covers the binary and the source:

    sha256sum -c SHA256SUMS

The binary is a reproducible build of `ucddscan.c`. With zig 0.17.1:

    zig cc -target arm-linux-gnueabihf.2.20 -O1 -s ucddscan.c -o ucddscan -ldl

That gives a byte-identical file, so you can build it yourself instead of trusting the binary.

## Run

Copy it to the player (USB stick, or `/tmp` with `chmod 755` if the stick is mounted noexec).
It can run while the player is idle or playing. Then:

    LD_LIBRARY_PATH=/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib ./ucddscan > /tmp/regions.txt 2>&1

That is the media manager's library path on a DP-UB820. If your shell has `tr`, `grep`, `cut`
and `pidof`, you can take the value from the running media manager instead:

    LD_LIBRARY_PATH=$(tr '\0' '\n' < /proc/$(pidof apl_medm)/environ | grep '^LD_LIBRARY_PATH=' | cut -d= -f2-) ./ucddscan > /tmp/regions.txt 2>&1

The output is about 840 lines. To scan only some ids, give a hex range: `./ucddscan 330 334`.
