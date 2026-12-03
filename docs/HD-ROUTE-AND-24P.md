# Native player: HD route, 24p HDMI preset and lossless routing (2026-11-29 to 2026-12-01)

This follows [NATIVE-PLAYER.md](NATIVE-PLAYER.md) and [NATIVE-PLAYER-POLISH.md](NATIVE-PLAYER-POLISH.md). It covers
the per-file choice between the two decoder routes, setting the HDMI mode before PLAY the way the disc player does,
the 2026-12-01 retry fix for that preset, and which lossless builds go to which route. The sources are
`examples/player/ub820run.sh` and `examples/player/ub820play.c`. Method only: the patched `vcavsrv` copies are made
locally from your own unit and are not in this repo.

> **Status 2026-12-03: fixed.** From 2026-12-01, HD-route films played with sound but **no picture**. The cause:
> on the DIVX use case, mocserver takes the picture geometry from the (decoder 0, type 0x16) stream-attribute table,
> and after a reboot that table holds an idle default (source 720x576, display size **0x0**). Nothing of ours ever
> filled it in. `ub820play` now reports the film's size there right after `BindDecoder`: attributes 0x1b/0x1c source
> height/width, 0x1d/0x1e display height/width, 0x13 aspect (1 = 16:9). It puts the idle default back when the film
> ends. The launcher passes the size as `VMOCDIVXVID=WxH`. TV-verified: 1280x720; 1920x800 (bars top and bottom);
> 1488x1080 (bars left and right). The `/conf/ub820.no_hdroute` workaround is no longer needed. The lossless + 24p →
> 4KOTT rule in §5 was an early, partial reading of the same fault, and is still in place.

**Tags:** [M] = measured on the device, [C] = confirmed in code (disassembly or source), [I] = inferred.

## 1. Two routes, chosen per file

Until 2026-11-30 every file played on the 4KOTT route. The launcher now picks a route per file.

| Route | ub820play | MOC routing | Used for |
|---|---|---|---|
| **HD** | `--hd` | SW_DIVX (0x12) + play mode 7, the DIVX use case | ≤ 1920x1088, SDR, not hardware MPEG-4 |
| **4KOTT** | `--4k` | SW_VIDEODL (0x13) + play mode 8 | larger files, HDR, an HEVC whose colour can't be read, hardware MPEG-4 (DivX/Xvid), lossless + 24p builds (§4), or when a `vcavsrv` is already running |

- **Off switch:** the 0-byte flag `/conf/ub820.no_hdroute` (or `/tmp/ub820.no_hdroute`) gives 4KOTT for everything.
  `UB820_ROUTE=hd|4k` forces a route.
- **Why bother:** the 4KOTT use-case change tears down the home UI (`ACEMGR Final`), and gserver repaints plane 7
  several times while it does. On the NAS films the route change caused 8-9 plane re-points on 4KOTT and 1-2 on the HD
  route, and the home is never torn down [M]. It also fixes a 4KOTT bug: 1920x1040 films dropped from 4K24P back to
  4K50P at the first picture, and on the HD route they keep 24p [M].
- **The old reason for "4KOTT for everything" is gone.** On 2026-11-28 gserver kept drawing the home over the video on
  the DIVX route. Now `subovl` owns plane 7 for the whole play (loading black, then the transparent subtitle plane). In
  17 HD-route runs, two of them 2.5 and 8 minutes long under a live admin-panel page, gserver flipped plane 7 during
  play only once, after an HDMI sync event [M].

### 1.1 Typed audio reports on the HD route

- **Problem [M]:** with a plain `--hd`, a 24p film stayed at 4K50P and the audio coding read Dolby Digital.
- **Cause [C]:** `vcavsrv` reports every stream attribute under stream type **0x19** (STREAM_VIDEODL). On the DIVX
  route, mocserver reads the attribute table of type **0x16** (STREAM_DIVX).
- **Experiments [M]:**

  | Variant | Result |
  |---|---|
  | `VMOCAVDEV=0x13` with play mode 7 | use case 4KOTT, home torn down. Ruled out |
  | `UB820_VFTYPE=0x16` only | 4K24P, but the audio coding read PCM |
  | all 9 `vcavsrv` report sites typed 0x16 | 4K24P and DTS-HD MA, but 1040-line films fell back to 4K50P at their first picture |

- **Final design:** retype only the two **audio** report sites. The video format comes only from ub820play's `--vf`
  preset, sent under 0x16 (`UB820_VFTYPE=0x16`). `vcavsrv`'s own video reports stay on 0x19, which the DIVX route
  ignores, so 1040-line films keep 4K24P.

  | vaddr | Function | Typed on HD |
  |---|---|---|
  | 0x15936 | per DSP audio-info event (the coding-type table at 0x1db88) | yes |
  | 0x16626 | audio attributes at AVD open | yes |
  | 0x15802, 0x15b22, 0x15d3a, 0x16132, 0x16900, 0x16b58, 0x16c7a | video and other reports | no |

- The launcher makes `/tmp/vcavsrv.hd` per film from the build it would bind anyway. It checks that each byte is 0x19
  before writing 0x16, checks again afterwards, and falls back to 4KOTT with a log line if either check fails. The file
  offsets are the same in the stock binary and in every patched build (file offset = vaddr − 0x10000).
- **Stale 24p format at the next start [M]:** ub820play's teardown "neutral format" report is sent under 0x19, so the
  0x16 table kept the previous film's 24p format. Before every HD session the launcher now sends
  `mocreport 0 0x16 0x98=3 0x10=3`.

### 1.2 HDR detection for HEVC

The HD route doesn't carry `vcavsrv`'s video reports, which is how 4KOTT signals HDR, so **HDR must stay on 4KOTT**.
The on-device ffmpeg has no HEVC decoder and prints no colour information unless the container carries it.

- **`hevc_vui` (in ub820run.sh):** search the SPS for the VUI colour description (primaries 9, transfer 16 (PQ) or
  18 (HLG), matrix 9) as a 24-bit pattern at any bit offset. The SPS comes from the hvcC extradata or Annex-B, with
  emulation-prevention bytes removed, searched up to the next start code or 1 KB.
- **Checked [M]:** four 4K HDR films read PQ, and six SDR HEVC files read SDR. No SPS found means 4KOTT.
- **Limit:** a PQ/HLG stream that signals other primaries or matrix coefficients (non-standard, not seen) would read
  SDR and take the HD route without HDR signalling.

### 1.3 Remote keys on the HD route

The home stays alive under the film, so the HD route also blocks OK, LEFT and RIGHT (`0x82,0x87,0x88`) from apl_mgr.
That fills the `ub820keys --block` list (8 entries, its maximum). Every other key still reaches apl_mgr: HOME makes it
redraw the UI for up to ~1 s before our stop.

## 2. HDMI mode set before PLAY (the disc player's way, 2026-11-29 evening)

**What the disc path does [C]:** on a UHD disc, apl_bdv reports the coming title's video format
(`VF_Pre:15 OutFormat:7 OutRate:3`) about 4 s before `AVD_Start`. mocserver switches HDMI then, and the TV re-syncs while
the disc is still on its loading or menu screen.

**Ours:** `ub820play --vf CODE`.

- After `vcavsrv`'s open-time placeholder report and before PLAY, the player reports the film's real MOC VideoFormat
  through `_MOC_ReportStreamAttributes(dec 0, type, {0x98, code}, {0x10, code})`. It waits for HDMI (monitor
  attribute 0xef) to settle, then `UB820_VFSETTLE` (2500 ms) more so the TV can lock behind the loading screen.
- The launcher passes `--vf` for 24p films: 2160p 23.976 → 0xf, 24 → 0x10; 1080p 23.976 → 5, 24 → 6. 25/50 and 30/60
  films already switch before PLAY through the 0x1b clock family.
- It also sets `UB820_WARMUP=auto`: the old warm-up restart (NATIVE-PLAYER-POLISH.md §3) runs only if the preset did
  not reach 4K24P (0xef = 0x44).
- **Teardown:** the player reports the neutral placeholder back. Without this, the next start re-applied the previous
  film's 24p format and caused a 66 → 68 → 66 "stale-mode flash".

**Measured [C]:**

| Run | HDMI changes, launch → stop | PLAY → first picture | Launch → picture |
|---|---|---|---|
| old warm-up start (2001) | 66 → 68 → 66 → 68 | 4.9 s, then the restart | 24.7 s |
| preset (2001, after a 24p play) | 66 → 68 once, 2.6 s before PLAY | 0.15 s | 13.3 s |
| preset (Oppenheimer 1080p, code 5) | 66 → 68 once | 0.05 s | |
| preset from the TV (Media tile → Continue → Resume) | 66 → 68 once, during the loading screen | 0.25 s | 17.5 s from OK |

The cadence stayed at 24.0 pictures/s at the start, after a seek and after an audio switch.

### 2.1 Retry when HDMI does not switch (2026-12-01)

- **Symptom:** a second film started right after another got no HDMI switch within the 8 s wait. PLAY went ahead on
  the old mode and the TV showed "no signal" for the whole clip. Normal switches take 4.5-5.1 s.
- **Fix (ub820play):** if HDMI has not changed after `UB820_VFRETRY` ms (7000), the format is reported once more, and
  the total wait is now `UB820_VFWAIT` ms (14000). When the output is already 4K24P there is no wait at all.

## 3. Lossless audio: automatic when Setup says Bitstream (2026-11-29 night)

- **Read [C]:** the launcher reads the Setup's Bitstream/PCM choices **read-only** from mocserver's key store
  (`/proc/<mocserver>/mem`, keys 0x1b6 DTS, 0x1b8 TrueHD, 0x1b9 DTS-HD). It does this only for the analysed mocserver
  build (checked by md5) and only when the values are sane; otherwise there is no automatic lossless.
  `ub820run.sh --llsetup` prints what it read.
- **A manual switch wins:** `ub820.lossless` = always on, `ub820.lossless.off` = off, neither = automatic.
  `UB820_LLAUTO=0` turns the automatic mode off. The web remote has the three states; the TV panel row toggles on and
  automatic.
- **Unverified:** that a 0 in those keys means PCM. That needs a Setup change on a unit whose Setup is Bitstream.

## 4. Lossless + 24p films go to 4KOTT (2026-11-30)

- **Symptom [M]:** 1080p H.264 demo clips with TrueHD, DTS-HD MA or DD+ and automatic lossless, at 23.976/24 fps, played
  with sound and a **black picture** on the HD route. The builds involved were the lossless builds that also carry the
  24p bytes (`vcavsrv.ll2_thd.24p`, `ll2_ma.24p`, `ll_all.24p`).
- The same clip on 4KOTT with the same build showed the picture, with lossless audio and 24p (confirmed on the TV).
  HD-route films on the plain 24p build (`v24`) or `ll2_core` were always fine.
- **Rule:** a film whose `vcavsrv` build is `vcavsrv.ll*.24p` routes to 4KOTT. `UB820_ROUTE=hd` still forces HD.
- **Cause:** not known. It is somewhere in how those builds' reports interact with the DIVX attribute table [I].

## 5. Open points

- **Home flash after an HDMI sync event on the HD route** [M], once in about 10 runs with seeks. The live home portal
  repaints on `HDMI Syncmode:0`, and subovl checks plane 7 only once a second during play. Fix: check every ~100 ms.
- **ub820play's neutral report is always type 0x19.** The launcher works around it with the `mocreport` above; a
  one-line ub820play fix would be better.
- **Not tested on HD:** hardware MPEG-4, Dolby Vision (always 4KOTT), and the long-film session renewal (no longer
  triggered, because the player drains the server's events).
- **Teardown hang [M], once:** a 4K24P → 4K50P switch at a stop waited ~15 s for HDMI/HDCP with the TV idle.
  ub820play's watchdog killed it and did the MOC unroute and home restore itself. It happens on both routes.
