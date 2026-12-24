---
title: The verdict
nav: The verdict
group: using it
desc: One sentence that says how the machine is doing, and what is behind it.
---
## Four answers

| Verdict | Colour | What to do |
|---|---|---|
| **Calm** | green | nothing |
| **Busy** | blue | nothing; something is working, and that's allowed |
| **Stressed** | orange | look at what it names |
| **Critical** | red | time to close something |

After the headline comes the evidence: the numbers it is based on, and the process responsible where there is one. That process is marked `»` in the terminal's list. If several things are wrong the worst is the headline and the others follow after "also"; in the window, **Show all** lists every finding.

## What it looks for

| It says | Because |
|---|---|
| The machine is thrashing | swapping so hard that little else gets done |
| Memory pressure, Memory is very tight | swapping has started, or little is left |
| Memory use is climbing steadily | for minutes on end, as a leak does |
| The CPU is saturated, CPU is working hard | every core is loaded, or programs wait for one |
| Single-threaded bottleneck | one program fills one core; more wouldn't help |
| Work is queuing up faster than it can run | the load is well above what the cores can take |
| Work is running on the slow cores | the slow cores are full, the fast ones aren't |
| The CPU is thermal-throttling, overheating | it slows itself down to stay cool |
| Disk I/O is the bottleneck | programs wait for the disk; it names the busiest |
| A disk is slow to respond, or saturated | measured from how long its requests take |
| An SSD is wearing out, or warns about itself | from the drive's own health record |
| A network card is dropping packets | the link has errors, or the machine can't keep up |
| Zombie processes are accumulating | a program isn't cleaning up after what it started |

Not every system can tell all of this. [What yours can](/platforms/).

## Pressure

On Linux, small chips under the verdict show **pressure**: how much of the last ten seconds programs spent waiting for the CPU, for memory or for the disk. It is the kernel's own measurement, and often a better sign than load: a machine at 100% CPU with no pressure is simply well used.

## Reading memory

Systems fill free memory with cached files and give it back on demand, so "used" looks alarming when nothing is wrong. The number that matters is **available**. rb's verdict goes by that, and by whether the machine is actually swapping.
