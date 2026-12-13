# PC-side diagnostics for the player (2026-11-30)

Three bash scripts that run on the PC and reach the player over SSH. They are read-only on the player and write
their logs on the PC only (`~/ub820-media/watch/`). Set `UB820_HOST=<player-ip>` and, optionally,
`UB820_KEY=<path to your ssh key>` first. Background: [docs/DIAGNOSTICS.md](../../docs/DIAGNOSTICS.md).

| Script | What it does |
|---|---|
| `ub820klog.sh` | Streams the kernel log live. One SSH session holds `/dev/kmsg` open, and each record is written with the PC time, the player's uptime and the log level. It reconnects every 10 s, skips records it already has (by sequence number), and marks overruns, reboots and lost connections. With an SSH keepalive of 5 s x 3, a freeze is timestamped to within about 15 s. |
| `kdiag.sh` | `log [N]` and `follow` read that stream. `blocked` (SysRq-W), `mem` (SysRq-M) and `timers` (SysRq-Q) print kernel reports. `ps` lists every thread with its state and wait channel, `cpu [S]` gives per-thread CPU %, `irq [S]` gives interrupts per second, and `modules` lists loaded modules. Only report-type SysRq keys are offered. |
| `ub820watch.sh` | A health line every 10 s: load, memory (free, available, cached, slab, shmem) and play state/position/lead. Every 60 s it also logs the top processes and the Wi-Fi link. |
| [`../player/conscap.c`](../player/conscap.c) | Runs **on the player** (root). Captures the daemons' `/dev/console` output (mocserver, `apl_*`, `[ESL]`) into a file for N seconds, then restores the console. Hardware alternative: the serial header, see [DIAGNOSTICS.md §6](../../docs/DIAGNOSTICS.md). |

Run the first and last detached (for example `setsid ./ub820klog.sh &`). Stop them with `pkill -f ub820klog.sh` and
`pkill -f ub820watch.sh`.

## Cautions

- **The console stays at the stock level 7.** The big SysRq reports (`mem`, `blocked`) also go out on the
  115200-baud UART and can stall a CPU for a second or two. Don't run them during playback.
- **Never write traces into the player's `/tmp`.** It is tmpfs with no swap. A trace that filled it once starved
  YouTube and wedged the decoder until a reboot.
