---
title: What it costs to run
nav: What it costs
group: reference
desc: A monitor that eats a core is part of the problem, so this is measured.
---
All four at once, on one busy machine, refreshing once a second:

| | CPU, of one core | Memory |
|---|---|---|
| **rb**, reading the GPU too | **0.9%** | 9 MB |
| top | 1.1% | 6 MB |
| btop | 1.5% | 34 MB |
| htop | 6.1% | 9 MB |

rb used the least CPU of the four while also reading the GPU, the sensors and the open ports. top uses less memory.

Next: These are the numbers of the current source on Linux. 0.8.0 uses more than twice that CPU.

## How it was measured

An i5-12400F (12 threads) with an RTX 4060, about 540 processes, the machine compiling throughout; terminals of 120×30; the median of three runs of 35 seconds. CPU time is the kernel's own count, helpers such as `nvidia-smi` included. With 1,700 processes: rb 1.8%, top and btop 3.0%, htop 9.2%.

Do it on yours, with any monitors you like:

```sh
tests/cost.py 35 "rb=build/rb --tui" btop "htop=htop -d 10" "top=top -d 1"
RB_PHASE=1 rb --bench    # what each part of rb costs
```

## Why it is cheap

- **A process that hasn't run isn't read again.** The kernel keeps a clock of the CPU each process has used, and asking for it is much cheaper than reading the process. On a desktop three in four haven't moved.
- **New processes are found by number.** The kernel hands out pids in order, so rb asks about the few since last time and doesn't list all of `/proc`.
- **Slow things are read slowly.** Drives, sensors and the GPU have their own pace.
- **What you aren't looking at isn't collected.** The connection table, the GPU's processes and home directory sizes are read while they're on screen.
- **Only what changed is drawn.** A list of 40,000 processes draws as fast as one of 400.

The first two are Linux's; macOS and Windows read their process tables the usual way.

## Starting up

The first picture has real numbers in it after a few milliseconds: about 7 ms on an M1. Slow one-time probes run just after.
