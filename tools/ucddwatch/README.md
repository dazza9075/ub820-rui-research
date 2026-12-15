# ucddwatch

A read-only activity check of reserved memory regions on Panasonic UniPhier PXs3 Blu-ray players
(tested on a DP-UB820). Use it to find a region nothing is using, for example a donor buffer for
[`eslfix`](../eslfix/).

For each region id given, it maps the region the same way the player's libraries do
(`UCDD_Map_Mem` from `libucdd.so`). Every INTERVAL seconds it prints a checksum of the contents and
how many 32-bit words are non-zero. At the end it prints, per region:

- how many intervals it changed in: any change means `IN USE`;
- its most common 32-bit value and that value's share;
- the share of `ffffffff` words.

On these players, memory nobody has written since power-on reads as almost all `ffffffff` with
scattered single-bit dropouts (about 99%). **"no change seen" plus "ffffffff 99%"** is the strongest
sign a region is unused. All zeros, or any other content, means something has written it.

The region map changes with what the player is doing (for example, a DVD and a Blu-ray reserve
different regions), so run it in the situation you care about.

What it does and does not do:

- It only reads. It writes nothing to the regions, writes no files and changes no settings.
- It unmaps everything before it exits.
- Each sample reads every region in full (8 MB for a 1080p buffer), which costs about a second of
  CPU per region. Keep to a few regions and an interval of 5 seconds or more.
- It needs root.

## Verify

    sha256sum -c SHA256SUMS

The binary is a reproducible build of `ucddwatch.c`. With zig 0.17.1:

    zig cc -target arm-linux-gnueabihf.2.20 -O1 -s ucddwatch.c -o ucddwatch -ldl

## Run

    LD_LIBRARY_PATH=/lib:/usr/lib:/usr/X11R6/lib:/usr/dtvrec/lib:/usr/local/lib ./ucddwatch 5 24 331 25d 330

That is: every 5 seconds, 24 samples (2 minutes), regions `0x331`, `0x25d` and `0x330`.

Measured on a DP-UB820 with a Blu-ray playing, before any subtitle test: `0x330` was all zeros (it
had been full of data at idle, so something cleared it when the disc started: in use). `0x331` was 99%
`ffffffff` with single-bit dropouts and did not change in 30 seconds (untouched since power-on).
