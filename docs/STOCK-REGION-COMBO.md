# DP-UB820 stock firmware: the hidden remote-control DVD region service

**Status:** derived from static analysis of firmware 1.82. **Untested on a stock player.** Use at your own risk.

## What it is

Unmodified UB820 firmware contains a hidden service routine that sets the **DVD** region. It is driven only by
infrared remote key presses. It runs on every boot; no service mode or special setting is needed.

## The sequence (11 key presses)

| # | Button | Panasonic IR function code |
|---|---|---|
| 1 | OK | 0x82 |
| 2 | 6 | 0x15 |
| 3 | *(no button on the normal remote)* | 0x89 |
| 4 | REW (◀◀) | 0x04 |
| 5 | *(no button on the normal remote)* | 0xF2 |
| 6 | AUDIO | 0x33 |
| 7 | 8 | 0x17 |
| 8 | **new DVD region 1-8**, or **9** = restore the stored default region | 0x10-0x17 (1-8), 0x18 (9) |
| 9 | *(no button on the normal remote)* | 0x91 |
| 10 | **any key** confirms. **OK** (normal mode) is recommended. **4** confirms in "service" mode (see below) | |

The digit 0 is not accepted.

## You need an IR blaster, not just a learning remote

- Three of the codes (0x89, 0xF2, 0x91) do not appear to exist on the consumer remote, so a learning remote cannot
  copy them.
- You need a device that can generate Panasonic (Kaseikyo) IR frames, for example IrScrutinizer with a USB IR
  transmitter, a Flipper Zero, or a Broadlink with a generated code.
- Method:
  1. Capture the **OK** button of your own UB820 remote with a tool that decodes Panasonic/Kaseikyo. It should show
     function **0x82** (130).
  2. Keep its address (device/sub-device) and generate the other codes by changing only the function byte. Let the
     tool compute the checksum.
  3. If OK does not decode to function 0x82, these codes are wrong for your setup. Stop.
- Make sure the player's remote-code setting matches the address you capture.

## Preconditions

- The player must be **switched on** and running normally, for example at the home screen. A disc is not needed, and
  an empty tray is fine.
- **IR only.** The network remote, the smartphone app and HDMI-CEC (TV remote) do not reach this routine.
- **No time limit** between presses. Holding a key down does not count as extra presses.
- A wrong key resets the sequence silently. Start again from OK; if in doubt, press some other key first.
- Each key **also does its normal job**: OK selects the highlighted item, digits, AUDIO and REW act as usual. Start
  from a screen where that is harmless.

## What you'll see

- Nothing special while you enter the keys.
- After the 10th (confirm) press, the player shuts down and should restart by itself within about 30 seconds. (This
  was seen with community-modified firmware, which uses the same code here.)
- There is **no "success" message**. To check, play a disc of the new region.

## What it changes

| Last two steps | Effect |
|---|---|
| region 1-8, confirm with OK (or any key except 4) | DVD region = that number, normal region checking |
| region 1-8, confirm with 4 | DVD region = that number, and the player's low-level DVD region check is switched off ("service" mode). The DVD player software still uses the region you set |
| 9, any confirm key | DVD and Blu-ray regions go back to the player's stored default; service mode off |

- **Blu-ray region cannot be changed this way.** The stock routine changes only the DVD region (option 9 can only
  restore the stored default).
- The setting is stored in the player and survives power cycles.
- No region-change counter was found in the firmware, so the usual five-change limit of PC drives does not appear to
  apply. This is not proven.
- Each use also resets one unrelated internal setting to its default value; its purpose is unknown.

## Caveats

- Derived from static analysis of firmware 1.82. **Untested on a stock player.** Other firmware versions may differ.
- It is not known whether the player's front-panel controller passes the three "no button" codes through. If it does
  not, the sequence cannot work.
- For Blu-ray region changes, the known methods need modified firmware or factory/service tooling.
