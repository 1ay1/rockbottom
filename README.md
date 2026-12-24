# rockbottom

**A system monitor that reads the numbers for you.** One sentence at the top
says whether your computer is fine and, if it isn't, which process is to blame.
In a window or in the terminal, on Linux, macOS and Windows. One binary, MIT.

<p>
  <a href="https://github.com/1ay1/rockbottom/actions/workflows/ci.yml"><img src="https://github.com/1ay1/rockbottom/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/1ay1/rockbottom/releases/latest"><img src="https://img.shields.io/github/v/release/1ay1/rockbottom?label=download" alt="latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/img/window-overview-light.webp">
  <img src="docs/img/window-overview-dark.webp" alt="rockbottom's window: the verdict on top, dials for CPU, memory, disk and GPU, the last hour, apps as tiles and the busiest processes" width="880">
</picture>

**[Website](https://1ay1.github.io/rockbottom/)** ·
**[Documentation](https://1ay1.github.io/rockbottom/docs/)** ·
[Keys](https://1ay1.github.io/rockbottom/keys/) ·
[Releases](https://github.com/1ay1/rockbottom/releases) ·
[Issues](https://github.com/1ay1/rockbottom/issues)

## Install

Linux and macOS:

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/rockbottom/master/install.sh | sh
```

Windows 10 or newer, in PowerShell:

```powershell
irm https://github.com/1ay1/rockbottom/releases/latest/download/install.ps1 | iex
```

Then run `rb`. The installer checks the SHA-256 and needs no administrator
rights; the same line updates it. [Details, options and uninstalling](https://1ay1.github.io/rockbottom/install/).

> **0.8.0, the current release, is the terminal version**, plus the tray icon on
> Windows. The window, the Mac's menu-bar item and the Linux tray are on `master`
> and come with the next release. To have them now, [build it](#build).

## What it does

- **It tells you.** *Memory pressure — actively swapping. The CPU is saturated.
  Disk I/O is the bottleneck.* With the evidence, and the process behind it.
  It also notices leaks, throttling, worn SSDs and dropped packets.
  [Everything it looks for](https://1ay1.github.io/rockbottom/verdict/).
- **You find things.** `/` filters by name, or `port:8080`, `cpu:>20`,
  `mem:>1g`, `user:ana`, `!not`. `t` shows who started what.
- **You act.** `x` ends a process, `K` forces it, `r` changes its priority. It
  always asks first. [Processes](https://1ay1.github.io/rockbottom/processes/).
- **You look closer.** CPU, memory, network, GPU (NVIDIA, AMD, Intel, Apple),
  disks, sensors, ports, and who is using a shared machine, each starting with
  what the numbers mean.
- **You look back.** The window and the tray keep the last hour, and name the
  apps behind a spike.
- **It looks how you like.** [Over 600 themes](https://1ay1.github.io/rockbottom/themes/),
  tried on live, and any font you have.

`rb` starts in the background, as an icon in your tray or menu bar. `rb` again
opens [the window](https://1ay1.github.io/rockbottom/window/). Where there can't
be one, as over ssh, you get
[the terminal version](https://1ay1.github.io/rockbottom/terminal/), and
`rb --tui` is always that:

<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/img/term-main-light.webp">
  <img src="docs/img/term-main-dark.webp" alt="rockbottom in a terminal: the verdict, CPU, memory, network and disk panels, and the process list" width="880">
</picture>

## Keys

| Key | |
|---|---|
| `/` | filter |
| `↑` `↓` `Enter` | choose, open |
| `x` `K` | end, force kill |
| `t` | list or tree |
| `1` … `9` | a pane, or a page of the window |
| `T` | themes |
| `?` | all of them |

[Every key, for the window and the terminal](https://1ay1.github.io/rockbottom/keys/).

## What it costs to run

| once a second | CPU, of one core | Memory |
|---|---:|---:|
| **rb**, reading the GPU too | **0.9%** | 9 MB |
| top | 1.1% | 6 MB |
| btop | 1.5% | 34 MB |
| htop | 6.1% | 9 MB |

The current source on Linux, all four at once on a busy i5-12400F with 540
processes; 0.8.0 uses more than twice that CPU.
[How it was measured, and why it is cheap](https://1ay1.github.io/rockbottom/cost/).
`tests/cost.py` does it on your machine.

## Something is missing

`rb --doctor` says what works, what doesn't and why; include it in a bug report.
See [troubleshooting](https://1ay1.github.io/rockbottom/troubleshooting/) and
[what each system can tell](https://1ay1.github.io/rockbottom/platforms/).

## Build

CMake 3.28 and a C++26 compiler: GCC 16, Clang 22, or current MSVC.

```sh
git clone --recurse-submodules https://github.com/1ay1/rockbottom
cd rockbottom
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/rb
```

On a Mac, `brew install gcc cmake` first. For Windows, and for a fully static
Linux binary, see [building](https://1ay1.github.io/rockbottom/build/).

[How it works](https://1ay1.github.io/rockbottom/internals/) is a tour of the
source. [maya](https://github.com/1ay1/maya) draws the terminal,
[mayag](https://github.com/1ay1/mayag) the window, and
[jaal](https://github.com/1ay1/jaal) runs both.

The documentation is Markdown in [`site/pages`](site/pages). `python3 site/build.py`
turns it into `docs/`, which GitHub Pages serves, and `site/stage/shots.sh` takes
the pictures again.

## License

MIT, see [LICENSE](LICENSE). The vendored maya, mayag and jaal are MIT too.
