# rockbottom

**A system monitor that reads the numbers for you.** One sentence at the top
says whether your computer is fine and, if it isn't, which process is to blame.
In a window or in the terminal, on Linux, macOS and Windows. One binary, MIT.

<p>
  <a href="https://github.com/1ay1/rockbottom/actions/workflows/ci.yml"><img src="https://github.com/1ay1/rockbottom/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/1ay1/rockbottom/releases/latest"><img src="https://img.shields.io/github/v/release/1ay1/rockbottom?label=download" alt="latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

<p>
  <img src="assets/rockbottom.gif" alt="rockbottom: the verdict says memory pressure, actively swapping; CPU, memory, network, disk and the process list below" width="800">
</p>

[Website](https://1ay1.github.io/rockbottom/) ·
[Releases](https://github.com/1ay1/rockbottom/releases) ·
[Issues](https://github.com/1ay1/rockbottom/issues)

## Install

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/rockbottom/master/install.sh | sh
rb
```

The installer downloads the release for your machine, checks its SHA-256, puts
`rb` in `~/.local/bin` and adds that directory to the startup files for Bash,
zsh, fish and login `sh`. Open a new terminal and run `rb`.

On **Windows** (10 or newer), in PowerShell:

```powershell
irm https://github.com/1ay1/rockbottom/releases/latest/download/install.ps1 | iex
rb
```

It verifies the SHA-256 the same way, installs `rb.exe` to
`%LOCALAPPDATA%\Programs\rockbottom` and adds that directory to your user Path
(no administrator rights needed). See [Windows](#windows) for the tray icon.

Prebuilt binaries: Linux x86_64 and arm64, macOS on Apple Silicon, and Windows
x64 (built with MSVC against the static C runtime, so no VC++ redistributable is
needed; it also runs under emulation on Windows on ARM). The Linux binary needs
nothing but glibc 2.28 or newer (Debian 10, Ubuntu 18.10, RHEL 8). Where there
isn't one (Alpine, NixOS, older servers) the installer takes the `-musl` one
instead: fully static, runs on any kernel, and has no window. On an Intel Mac,
[build from source](#building). The
[release page](https://github.com/1ay1/rockbottom/releases/latest) has the
standalone binaries and checksums for a manual install.

### Window or terminal

One binary has all of it. `rb` opens the [window](#in-a-window) where there is a
screen to put it on, and the terminal version where there isn't: over ssh, on a
console, or when the display server doesn't answer. `rb --tui` is always the
terminal version, and `rb --tray` only the tray icon. `--sort`, `--filter`,
`--tree` and `--theme` work with both the window and the terminal.

The next sections describe the terminal version.

## The verdict

`htop` and `btop` show you the numbers. rockbottom reads them and answers "is my
computer okay?" at the top of the screen:

```
╭───────────────────────────────────────────────────────────────╮
│ ▲ Working hard — CPU is heavily loaded   chrome (pid 4160) …  │
╰───────────────────────────────────────────────────────────────╯
```

It's colour coded, so you can tell at a glance whether you need to care:

| Verdict | Meaning |
|---|---|
| **Calm** | Nothing to do. |
| **Busy** | Something is working, and that's allowed. |
| **Stressed** | Look at the process it named. |
| **Critical** | Time to close some things. |

The process responsible is marked `»` and highlighted in the list, so you don't
have to hunt for it.

Under the verdict, Linux **PSI pressure chips** show how long tasks sat waiting
on CPU, memory or I/O (`/proc/pressure`): "tasks stalled on I/O 40% of the last
10s" is the kernel telling you where the bottleneck is. When the disk is the
bottleneck, the verdict names the process doing the I/O.

## The main screen

- **CPU**: total load, every core, and a load graph.
- **Memory**: RAM and swap, with the used / cache / available split. Linux keeps
  free memory busy as cache, so "available" is the number that matters.
- **Disk**: read and write speed, and your drives, fullest first (btrfs
  subvolumes counted once).
- **Network**: download and upload per interface, with graphs.
- **Processes**: select, filter, sort and end processes. `●` marks a process
  that's working, `◆` one blocked on disk.
- **Per-process disk I/O**: from `/proc/<pid>/io`; sort by it with `i`.
- **Ports**: which program holds `:8080` (`:8080 +2` when it holds more), so an
  "address already in use" takes one look. Sort by it with `o`.
- **Battery**: charge in the corner, on laptops and phones.

## Detail panes

Press a number (or click a panel) for a full-screen pane with a system strip at
the top and a plain-language reading at the bottom. `Esc` backs out one layer;
number keys switch panes directly.

- **`1` CPU**: load over time, total and iowait, the 1/5/15 load averages read
  against your core count ("oversubscribed: tasks are waiting for a free core"),
  temperature, a distribution strip that catches a single-threaded process
  pinning one core, and every core with its clock. On Linux it reads the kernel's
  thermal-throttle counters, clock cap and cooling state, so a laptop that
  throttles at 70 °C is called out.
- **`2` Memory**: usage trend, used / cache / buffers / available, swap with a
  thrash detector, memory pressure, and the processes using the most memory.
- **`3` Network**: totals, then every interface with live graphs, lifetime
  totals, a burst detector and link state. For wifi: the network name, band,
  link speed and signal strength (from nl80211, without running `iw`).
- **`4` GPU**: load over time, VRAM, temperature, power against its limit,
  clocks, fan, encode and decode load, the processes using VRAM, and a reading
  ("VRAM is nearly full"). NVIDIA (`nvidia-smi`), AMD and Intel, plus Mali and
  Adreno on phones and single-board computers. Anything a GPU doesn't report is
  left out rather than shown as `N/A`; several GPUs stack.
- **`5` Disk**: read/write graphs, I/O pressure with a bottleneck reading, every
  filesystem with its device, free space, type and a fullness meter, and the
  processes using the disk right now.
- **`6` / `Enter` Process**: the selected process in full: command line, CPU and
  memory with its rank among all processes, disk I/O, threads, run state in plain
  words ("uninterruptible: waiting on I/O, can't be killed"), owner and listening
  ports.
- **`7` Users**: per person rather than per process, for shared machines. Every
  user with their share of the CPU, RAM, process and thread count, I/O, zombies,
  live login sessions (`●2`), and disk usage, including users with no running
  processes. Disk usage comes from quotas when the filesystem has them, otherwise
  from a background scan under a time budget, shown as `≥112G` while it runs and
  `—` when nothing has measured it yet. `Enter` opens a user's dashboard, `/`
  filters the roster, `f` filters the process list to that user, and `X` / `K`
  ends every process they own after a `y`/`n` confirm. It refuses `root` (and
`SYSTEM` on Windows), never
  touches `rb` itself, and follows the user by name, so a re-sort can't retarget
  the kill.

## Keys

| Key | Action |
|---|---|
| `↑↓` / `j k` | select a process |
| `g` / `G`, `PgUp` / `PgDn` | top / bottom, page up / down |
| `/` | filter by name or pid, or `user:` `state:` `port:` `cpu:` `mem:`, `!` negates |
| `^w` / `^u` | while filtering: delete the last term / clear it |
| `*` | pin the selected process to the top while the rest re-sorts |
| `t` | process tree ↔ flat list |
| `x` / `Del` | end the process (SIGTERM; on Windows, close its windows) |
| `K` | force-kill (SIGKILL; on Windows, End task) |
| `l` | send any signal (on Windows: close, end task, suspend, resume) |
| `r` | renice (on Windows, set the priority class) |
| `X` | end every process with this name |
| `y` / `n` | confirm / cancel a kill |
| `s` | cycle the sort column; `c` cpu · `m` mem · `i` i/o · `n` name · `P` pid · `o` port |
| `1`–`7` / `Enter` | open a detail pane |
| `p` / `Space` | pause / resume |
| `T` | theme picker |
| `?` / `h` | help |
| `q` / `Esc` | quit |

The mouse works too: click a row to select it, double-click to open it, click a
header to sort, right-click a process to end it, and the wheel scrolls lists and
panes.

### Themes

616 themes from [maya](https://github.com/1ay1/maya)'s registry: Catppuccin,
Gruvbox, Nord, Tokyo Night, Dracula, Solarized, Everforest, the Alacritty, iTerm
and Windows Terminal collections, and more. Press `T` and type. The picker docks
beside the live screen, so you judge a theme on the real process table (below
about 108 columns it's a centred card instead). rb remembers your choice.

## In a window

The same collectors and the same verdict, drawn on the GPU by
[mayag](https://github.com/1ay1/mayag): Metal on macOS, Direct3D 11 on Windows,
Vulkan on Linux.

- **Overview** has a dial and trend for CPU, memory, disk, GPU and battery, up to
  an hour of history (point at a spike to see which apps caused it), every app as
  a tile, the busiest processes, and network and disk traffic.
- **Apps** gives the tiles the whole page, by CPU or by memory.
- **Processes** is the table with the same filter language as the terminal, sort
  by any column, a tree you can fold, and a pin to hold one process at the top.
- **CPU**, **Memory**, **Disks**, **Network**, **Graphics**, **Sensors** and
  **Users** each open with what the numbers mean in a sentence, then show what
  the terminal's detail pane does: every core, swap and paging, volumes and drive
  health, connections and open ports, GPU engines, battery (time left, wear,
  cycles), who is logged in.

The sidebar keeps every subject's level in view, whichever page you're on. Point
at any chart to read what it was at that moment, and how long ago.

**Show all.** No list is cut short without a way to see the rest. **Show all** on
a card, the `+N` tile among the apps, or `A` on any page opens the whole list:
every process, app, connection, open port, interface, drive, sensor or user, or
everything there is to say about this machine. Type to search it, click a column
to sort, `Enter` to open a row. Processes are searched with the filter language.

The window can be any size from 480×400 up. Smaller, it drops the least useful
columns first and stacks the cards; larger, text and charts grow with it.
`Ctrl` (`⌘` on a Mac) with `+` and `-` changes the text size, `0` resets it, and
it is remembered.

Click a process or a tile and its window opens over the page:

- **Overview**: CPU, memory and disk with their trends and its rank among all the
  others, what stands out, then threads, open files, start time and command.
- **Family**: its parents and everything it started, added up. Click one to go there.
- **Network**: the ports it listens on and who it is talking to.
- **Control**: priority in five steps, every signal, and its details as text to copy.

End, force kill and pause sit at the bottom, and act on just that process, on it
and its children, on all of its name, or on the whole app. Right-click for the
same as a menu, or use the buttons on the row you point at. To deal with several,
tick them (`Ctrl`/`⌘`-click for one more, `Shift`-click for a range).

Ending always asks first: it lists what goes, how much memory that is, and warns
when it would take your session or the system down. If a process ignores being
asked to exit, rb says so after a few seconds and offers to force it.

Keys: `1`–`9` and `0` pages, `/` filter, `↑↓` choose, `Shift` with them to select
several, `←→` fold or go to the parent, `Enter` open, `x` end, `X` end all of that
name, `K` kill, `z` pause it, `r` priority and signals, `*` pin, `c m i n p o`
sort, `R` reverse, `t` tree, `A` show all, `T` themes, `F` fonts, `<` `>` refresh
slower or faster, `space` freeze the picture, `?` or `F1` for the list. On the other
pages the arrows scroll, and `c` and `m` size the apps by CPU or memory. `Ctrl`/`⌘` with
`V` pastes into any search.

Nothing needs the mouse. `Tab` and `Shift`+`Tab` go round everything that can be
pressed, with a ring to show where, and `Enter` or `Space` presses it; what it
lands on is scrolled into sight. While a sheet, a menu or a drawer is open `Tab`
stays inside it, and in menus and dialogs the arrows move too. The `Menu` key (or
`Shift`+`F10`) opens the chosen process's menu under its row. Rows themselves are
the arrows', so `Tab` passes the table by.

**The tree** (`t`) shows who started what, and where the work is: each line is as
thick and as bright as the CPU used by everything that hangs from it, so the
busiest process is at the end of the brightest line, however deep. BRANCH adds up
a process and all below it, its own part solid. Point at a row and the way to it
lights up. `-` folds the quiet branches, `+` opens everything, `←` and `→` walk
out and in. Scrolled down, the heading says whose children you are looking at.

**Refresh** in the sidebar sets the time between samples, from a quarter of a
second to five; `--refresh=MS` does for a start. Faster costs more CPU, and the
menu says how much. It is remembered.

`T` opens the themes beside the page, so you judge one on your own machine's
numbers: type to search, arrows to try, `Enter` to keep, `Esc` to go back. There
are 635. Twenty are designed for the window, with their own light behind the
panels: Northern Lights, Neon, Dusk, Haze, translucent Glass, monochrome
Terminal, Brutal's outlines and hard shadows, true-black Black. The rest are the
terminal's 615 schemes (Nord, Dracula, Catppuccin, Gruvbox and so on), charts
included. rb remembers your choice; `--theme NAME` picks one for a single
run and `--themes` lists them.

`F` opens the fonts the same way: every family you have installed, each row in its
own letters, worn as soon as you pick it. Numbers can have a font of their own, and
the text size is set there too. `--font=NAME` starts with one.

**About** is drawn from your machine: the hills are its cores' load coming toward
you, and the sun burns with the total. Click the letters.

### On Linux

The window needs Wayland. It draws with Vulkan, or on the CPU without it.

- **One window.** `rb` gives the prompt back and the window stays when you close
  the terminal. Running `rb` again takes you to that window; whether it may come
  to the front by itself is your compositor's decision.
- **A tray icon** comes with the window and stays when that is closed, wherever
  something shows tray icons: KDE, waybar and other bars, GNOME with the
  AppIndicator extension. `rb --tray` starts it without the window.
  - **Click it** for a panel beside it: the verdict, the levels, the last minute
    or the last hour with who was busy in it, the network, and the top apps. `×`
    quits an app, after asking; the other mouse button has more. Anything you
    click opens in the window. `Esc` or a click elsewhere closes the panel.
    GNOME can't show such panels: there a click opens the window.
  - Middle-click it for the window. `rb --tray-panel` opens and closes the panel
    too, for a key binding.
  - Its menu has the same in words, plus **Open in Terminal**, **Start at Login**
    and **Quit Rockbottom**.
  - Three styles: CPU history, CPU and memory, or the logo. The bars turn amber or
    red with the verdict, and in real trouble the icon asks for attention, which
    brings it out where the bar hides icons.
  - It remembers the last hour, in memory only, and a window you open takes it
    over.
- **`rb --install-app`** puts Rockbottom in your applications menu, icon included.
- **Match the system** in the themes follows your desktop's light and dark mode,
  and reduced motion is respected.
- **Apps, not processes.** A browser's helpers count as the browser.
- **A title bar of its own** where the desktop draws none, as on GNOME: drag the
  strip at the top, double-click it to fill the screen, resize by the edges.
- Window rules match the app id `rockbottom`.

### On a Mac

- **One app.** `rb` opens the window and puts Rockbottom in the menu bar. Close
  the window (its button, `⌘W` or `⌘Q`) and only the menu-bar item is left: the
  window's process ends, so it costs nothing until you open it again. **Quit
  Rockbottom**, in the menu-bar item's menu, ends both.
- **One window.** `rb` gives the prompt back and the window stays when you close
  the terminal. Running `rb` again brings that window forward.
- **Double-click the top** of the window to fill the screen, and again to go
  back. It follows your Mac's own setting for double-clicked title bars.
- **`rb --install-app`**, or **Add to Applications** in the Rockbottom menu, makes
  Rockbottom.app from the binary you have, icon included, so it's in Spotlight
  and the Dock. The installer updates it along with rb; after building from
  source, run it again.
- **The Dock icon is live**: its bars are the last seconds of CPU, and they turn
  amber or red with the verdict. **Live Dock Icon** in the menu turns that off.
- **Match the system** in the themes follows light and dark mode.
- The menu bar has every page and command, the title bar takes the theme's
  colours, the window opens where you left it, and full screen works.
- **Open in Terminal**, in the File menu and the menu bar item's own, starts the
  terminal version in the terminal you last ran `rb` from.

## macOS menu bar

It comes with the window and stays when that is closed. `rb --tray` starts it
without the window, and **Start at Login** does so for you.

- **Live icon.** Five styles: the logo's bars as CPU history with a memory gauge,
  CPU and memory as numbers, CPU / memory / GPU dials, network speed, or just the
  logo. It follows the menu bar's own colour and only turns orange or red when
  the verdict says something is wrong.
- **Click** for the panel, in the window's colours: the verdict, dials for CPU,
  memory, GPU and disk, CPU history with a bar per core (efficiency cores in
  teal), memory with the kernel's own pressure level and swap, network and disk
  traffic, and battery with the watts flowing in or out.
- **Every part is a way in.** Click a dial or a card for its page in the window,
  an app for its processes, **Show all** for every app.
- **What just happened?** The CPU graph covers a minute or, with **1h**, the
  last hour. Point at a spike to see when it was and which apps caused it. The
  busiest moment is named without asking. The hour is kept in memory only, and
  a window you open takes it over, so its timeline doesn't start empty.
- **What used my battery?** After two minutes unplugged, the battery card names
  the apps behind the drain since then, from the kernel's own per-process energy
  counters (Apple silicon, macOS 13 or later). That covers their CPU work. The
  screen, the GPU and system processes are shown together as the rest.
- **Top apps, not top processes.** Chrome is one row with its helpers added up,
  and Safari's web pages count as Safari. Rows hold still while the pointer is
  on them, so a click lands on what you aimed at.
- **Right-click an app** to quit it, force quit it, show it in Finder or open it
  in the window. Quitting an app lets it ask about unsaved work; anything
  harsher asks you first. System processes can't be quit from here.
- **Right-click the icon** for its style, the terminal version, **Start at
  Login**, and **Quit Rockbottom**.

Behind the icon it reads the levels the icon shows every two seconds and looks
at the processes every ten, or at once when the load jumps. With the panel open
it is all of it, every second. Temperatures, the costliest thing to read, are
read every 30 s until you open the panel. It slows down in Low Power Mode and
stops while the screen is off. It needs no permissions and sends no
notifications.

## Windows

rb on Windows is the same program, speaking Windows. The panes say **page
file** instead of swap, **handles** instead of open files, **priority class**
(Idle, Below normal, Normal, Above normal, High) instead of nice values,
**SYSTEM** instead of root, **RID** instead of uid, **hard faults** instead of
pageins and **suspended** instead of stopped. Process actions use Task
Manager's words: `x` **closes** a process's windows (it may ask to save), `K`
is **End task**, `l` opens **close / end task / suspend / resume**, and `r`
steps through the priority classes. A process that Windows marks critical is
never ended.

**The tray icon.** rb also lives in the notification area. Running `rb` starts
the icon if it isn't running, and it stays after you close rb. `rb --no-tray`
skips it; `rb --tray` starts only the icon.

- **Live icon**, coloured by the verdict, following the light or dark taskbar.
  Three styles: a CPU history chart with a memory gauge, CPU % as a number, or
  CPU, memory and GPU meters.
- **Hover** for health, CPU, RAM, GPU, network and the busiest process.
- **Click** to open the window, or bring it forward if it is open. **Open in a
  terminal**, in the menu, starts the terminal version in Windows Terminal (or
  the default terminal you picked in Windows settings).
- **Right-click** for live CPU, memory, GPU, network and disk readings, the
  busiest processes and a **Memory hogs** list. Each process has **End task**
  (asks first, checks the PID still belongs to the same process, refuses
  critical processes), **Open file location** and **Copy command line**. The
  menu also has the icon style, **Start with Windows** and **Quit rockbottom**,
  which closes the window too.
- **Quiet.** It never sends notifications. It samples every 2 s, using about
  0.5% of one core and ~25 MB.

Without administrator rights, everything above works. Temperatures, per-core
clocks, SMART health and Wi-Fi signal need data Windows only gives to drivers
or administrators, so those fields are left out (`rb --doctor` lists them).

## What it costs to run

A monitor that takes a large share of a core becomes part of the problem it's
describing, so rb is measured, not assumed:

| 1 s refresh | CPU (one core) | Memory | of it its own data |
|---|---:|---:|---:|
| **rb** (with its `nvidia-smi`) | **~0.9%** | 9 MB | 3.0 MB |
| top | ~1.1% | 6 MB | 2.2 MB |
| btop | ~1.5% | 34 MB | 23 MB |
| htop | ~6.1% | 9 MB | 4.7 MB |

rb uses the least CPU of the four, and it is the one also reading the GPU, the
sensors and who listens on which port. top is still smaller in memory: rb is one
static binary, and 6 of its 9 MB are its own code, mapped from the file.

Measured with `tests/cost.py`, which runs all four at once in 120×30 terminals
and reads their CPU time from the kernel's clocks: a 12-core i5-12400F with an
RTX 4060, about 540 processes, the machine busy compiling the whole time; the
median of three 35-second runs. With 1,700 processes on it the figures were
1.8% for rb, 3.0% for top and for btop, 9.2% for htop. Against 0.8.0 on the
same machine rb uses less than half the CPU it did.

Where the cost doesn't go:

- **A process that hasn't run isn't read.** The kernel keeps a CPU clock for
  every process, and asking it costs a quarter of reading `/proc/<pid>/stat`. If
  the clock stands still the process is as it was, and its row is handed out
  again; if it moved by next to nothing (a timer going off), the row gets the
  CPU it used and the rest is read every few seconds. On a desktop that is
  about three processes in four. The clock counts nanoseconds where `stat` counts
  hundredths of a second, so CPU reads `0.1%` where other monitors alternate
  between `0.0` and `1.0`.
- **`/proc` isn't listed to find new processes.** The kernel hands out pids in
  order and says which was the last, so the few numbers since are asked about
  one by one. Listing costs by how many processes there are; this by how many
  were started.
- **Ports without reading every file descriptor.** Which process holds a socket
  changes when a socket is opened, when a process forks, and when one ends, and
  each of those can be seen without looking: so only the processes that may
  have gained one are looked through, and a few others in turn. The sockets
  themselves are asked of the kernel directly, listening ones only, the way
  `ss` does; `/proc/net/tcp` walks the whole connection table to print them.
  This was more than half of what rb cost.
- **Fast signals every tick, slow ones on their own cadence.** CPU, memory,
  network and disk rates refresh each second, from files kept open and read
  with one `pread`. Filesystems, sensors and the GPU are throttled and cached;
  a sensor that takes long to answer (a drive, a board's ACPI) is asked every
  third time. `nvidia-smi` runs as one long-lived loop, and is asked for the
  fan and the power limit, nine tenths of what a reading costs, only while the
  GPU pane is open.
- **Expensive work only while you're looking.** The table of open connections,
  the per-process GPU table and the per-user disk scan are collected while
  their pane is open and not otherwise. A `/proc/<pid>/io` refusal is
  remembered rather than retried.
- **One drawing per sample.** maya repaints only the cells that changed, and
  the process table builds only the visible rows, so 400 processes or 40,000
  draw the same.
- **It opens immediately.** The first frame has real data in a few milliseconds;
  slow one-time probes (the Apple SMC sensor table, IOReport, Termux:API) run a
  tick later. On an M1 that took start-up from ~470 ms to ~7 ms.

The process and port shortcuts are Linux's; macOS and Windows collect as before.

Check it yourself: `tests/cost.py` compares any monitors you name, `rb --bench`
times the sampler without the UI, and `RB_PHASE=1 rb --bench` breaks the cost
down per collector.

## Platform

rockbottom is an OS-independent core (the verdict, the update loop, the units)
on a platform backend, one directory per OS under `src/core/platform/`.

- **Linux** reads `/proc` and `/sys`: PSI pressure, per-core clocks, the iowait
  split, per-process disk I/O, thermal throttling. On Android (Termux) it uses
  Termux:API for battery and wifi.
- **macOS** uses `host_processor_info` / `host_statistics64` for CPU and memory,
  `sysctl` for swap, uptime and model, `libproc` for processes and ports, IOKit
  for disk throughput, GPU and battery, and `getifaddrs` for the network. PSI,
  the iowait split and per-core clocks have no macOS equivalent, so those fields
  are left out.
- **Windows** uses `NtQuerySystemInformation` for per-core CPU time and the
  whole process table in one call (CPU, memory, I/O, handles and thread states,
  with no per-process access needed), `GlobalMemoryStatusEx` and the pagefile
  list for memory, `IOCTL_DISK_PERFORMANCE` for per-drive throughput and
  latency, `GetIfTable2` for the network, the extended TCP/UDP tables for ports,
  the SAM and Remote Desktop Services for accounts and sessions, and DXGI plus
  the WDDM GPU performance counters for the GPU. Windows keeps no load
  average, so rb computes one the way Linux does (an exponential average of
  runnable threads, over 1, 5 and 15 minutes) from the thread states it
  already reads. Without administrator rights, the owners of service processes
  come from the Service Control Manager. PSI, iowait, temperatures and per-core
  clocks have no unprivileged Windows equivalent, so those fields are left out.
  Windows has no signals, so rb uses Task Manager's actions: `SIGTERM` closes
  the process's windows (refused, not escalated, for a windowless process),
  `SIGKILL` is End task, `SIGSTOP`/`SIGCONT` suspend and resume, and renice
  sets the priority class. See [Windows](#windows).

There are no runtime dependencies, and rb sends nothing anywhere.

**CPU clusters.** On Apple P/E cores, Intel hybrid Core/Atom and ARM
big.LITTLE, each CPU is labelled with its cluster and the grid groups by
cluster. It's probed once at start-up (sysfs `cpu_core` / `cpu_atom` and
`cpu_capacity` on Linux, `hw.perflevel*` on macOS, the per-core
`EfficiencyClass` on Windows); a machine needs a ~15%
capability spread before anything is called a cluster. `rb --topology` prints
what was detected:

```
model     Apple M1
logical   8
clusters  heterogeneous — 4 Performance + 4 Efficiency
```

## When a panel is empty

Every collector leaves its field blank when the data isn't there (a masked
`/sys`, an ioctl that needs root, no NVMe drive) and the rest keeps running.
`rb --doctor` says which collectors work and why the others don't:

```
  gpu        yes  1 adapter(s): Apple M1
  psi        no   no PSI — /proc/pressure absent (Linux <4.20, CONFIG_PSI=n, or
                  not Linux). Verdict falls back to load/iowait heuristics.
  ssd        no   no SMART data — NVMe admin ioctl needs root, or no NVMe device
```

It always exits 0. Paste its output into any bug report about a blank panel.
`rb --selfcheck` is the strict version: it runs the real collectors, checks the
data is sane (a non-empty process list, rb's own pid present, CPU between 0 and
1, used ≤ total) and exits non-zero if not. CI runs it on every platform.

## Under the hood

Every quantity has a type that knows its unit, so mixing up bytes and hertz
doesn't compile:

```cpp
using Bytes = Strong<BytesTag, std::uint64_t>;      // storage / memory
using Hertz = Strong<HertzTag, std::uint64_t>;      // clock speed
struct Ratio { double v; };                         // a proportion, clamped [0,1]
template <class Q> struct Rate { double per_sec; }; // Q, per second

// the one way to turn Bytes into Bytes per second
constexpr ByteRate rate(Bytes delta, double dt_sec) noexcept;
```

rockbottom is an Elm-style program: a `Model`, messages, one `update` per
message and a pure `view`. [maya](https://github.com/1ay1/maya) draws it, and
[jaal](https://github.com/1ay1/jaal), maya's runtime, runs the loop, timers and
background thread.

| Layer | Where | Role |
|---|---|---|
| Units | `src/core/units.hpp` | strong unit types, and the formatting (`4.2G`, `118M/s`) |
| Data | `src/core/metrics.hpp` | the `Snapshot` value types and the `Verdict` |
| Sampler | `src/core/sampler.*`, `verdict.cpp` | orchestration, deltas between ticks, the diagnosis |
| Platform | `src/core/platform/<os>/` | `linux/` reads `/proc` and `/sys`; `darwin/` uses mach, sysctl, libproc, IOKit; `windows/` uses NT, Win32, IP Helper, PDH, DXGI |
| Model | `src/model/` | what both frontends share: filtering, ordering, the kill plan, apps, the last hour, battery use (and the logo, in `src/brand.hpp`) |
| Terminal | `src/tui/` | `app.hpp` has `Model`, `Msg`, `update`, `view`; `widgets/` the panels, meters, graphs and detail panes |
| Window | `src/gui/` | the same shape, drawn by mayag |
| Tray | `src/tray/` | the Windows tray icon, the macOS menu-bar panel and the Linux tray item (its panel is `src/gui/panel.cpp`) |

The program declares the effects it may use and the events it reads, and the
compiler enforces it: rb's list of effects is empty, so it can't set the
terminal title, touch your clipboard or write to scrollback. The background
sampler captures nothing and every value crossing the thread boundary is checked
as safe to send. Layouts are measured with maya's responsive toolkit, so the
screen holds together at any terminal size (see
[Responsive Layouts](third_party/maya/docs/15-responsive.md)).

## Building

C++26 (GCC 16+ or Clang 22+) and CMake 3.28+. C++26 is required: jaal uses
structured-binding packs (P1061). The submodules are recursive (maya carries
jaal); if one is missing, CMake says which.

**Linux:**

```sh
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/rb
```

That has the window in it and needs only glibc from the system; Wayland and
Vulkan are loaded when it runs. It also needs a glibc as new as yours;
`packaging/linux` builds the one that is published, which runs on older systems.
`-DRB_GUI=OFF` builds the fully static one without the window.

**Windows** builds with MSVC (a current Visual Studio 2022 or newer, with the
C++ workload). From a *Developer PowerShell for VS*:

```powershell
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl
cmake --build build -j
.\build\rb.exe
```

**macOS** (Apple Silicon or Intel) builds with Homebrew GCC:

```sh
brew install gcc cmake
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -DCMAKE_BUILD_TYPE=Release   # picks Homebrew's newest g++
cmake --build build -j
./build/rb
```

Override the compiler with `-DCMAKE_CXX_COMPILER=g++-15` or `CXX=…`. Apple's
libc++ doesn't ship `std::move_only_function`, which maya needs, so macOS builds
use GCC; `src/core/platform/darwin/mach_util.hpp` makes Apple's kernel headers
parse under it.

Cloned without `--recurse-submodules`:

```sh
git submodule update --init --recursive
```

## License

MIT, see [LICENSE](LICENSE). The vendored maya and jaal are MIT too.
