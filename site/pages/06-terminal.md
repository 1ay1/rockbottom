---
title: The terminal
nav: The terminal
group: using it
desc: The same readings and the same verdict, in text. For ssh, servers, and anyone who lives there.
---
```sh
rb          # over ssh or without a screen
rb --tui    # always
```

Next: `--tui` arrives with the next release. In 0.8.0 plain `rb` is the terminal version everywhere.

{shot:term-main|The main screen of the terminal version|the main screen}

## The main screen

- **CPU**: total, every core, and a graph.
- **Memory**: RAM and swap. "Available" is [the number that matters](/verdict/#reading-memory).
- **Network**: up and down for each interface.
- **Disk**: read and write speed, and your drives, fullest first.
- **Processes**: `●` is working, `◆` is waiting for the disk, `»` is what the verdict blames. PORT is what a program listens on: `:8080 +2` means two more.
- **Battery**, in the corner, if there is one.

## Panes

A number opens one, another number switches, [[Esc]] goes back. Clicking a panel works too. Each has a plain-language reading of what it shows.

### [[1]] CPU

Load over time, and the 1, 5 and 15 minute averages read against your number of cores. A strip shows how the work is spread, which gives away the program that can only use one core. Every core with its clock, the temperature, and whether the machine is throttling.

{shot:term-cpu|The CPU pane|pane 1}

### [[2]] Memory

The trend, what is used, cached, buffered and available, swap and how fast it is moving, and the biggest processes.

### [[3]] Network

Every interface with its graph and totals, bursts, and link state. For Wi-Fi: the network, band, speed and signal. Below, who is connected to what.

### [[4]] GPU

Load over time, video memory, temperature, power, clocks, fan, video encode and decode, and the processes using it. NVIDIA, AMD and Intel, and Mali and Adreno on phones and small boards. What a GPU doesn't report is left out. Several stack.

{shot:term-gpu|The GPU pane with load, video memory, temperature, power and clocks|pane 4}

### [[5]] Disk

Read and write, whether the disk is what everything waits for, every filesystem with its free space, and the processes using the disk now.

### [[6]] Process

The one you've chosen, in full; [[Enter]] opens it too. Command line, CPU and memory with its rank, disk, threads, owner, ports, and its state in words: "waiting on I/O, can't be killed". [[←]] goes to its parent and [[→]] to its busiest child.

{shot:term-process|The process pane for rustc|pane 6}

### [[7]] Users

For shared machines: each person's CPU, memory, processes, disk traffic, logins and disk space. [[Enter]] opens one, [[f]] shows only their processes, [[X]] ends all of them after asking. It refuses root, and never ends rb itself.

Disk space comes from quotas where there are any. Otherwise rb measures home directories in the background: `—` is not measured yet, `≥112G` is at least that much.

## The mouse

Click selects, double-click opens, right-click ends (after asking), a click on a heading sorts, and the wheel scrolls.
