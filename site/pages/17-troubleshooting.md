---
title: Troubleshooting
nav: Troubleshooting
group: reference
desc: Start with rb --doctor. It says what works, what doesn't, and why.
---
## A panel is empty

```sh
rb --doctor
```

Every source of data gets a line, with a reason if it has nothing:

```text
  gpu        yes  1 adapter(s): Apple M1
  psi        no   no PSI — /proc/pressure absent (Linux <4.20, CONFIG_PSI=n, or
                  not Linux). Verdict falls back to load/iowait heuristics.
  ssd        no   no SMART data — NVMe admin ioctl needs root, or no NVMe device
```

A "no" isn't always a fault: some things need root, and some your system [doesn't report](/platforms/).

## `rb: command not found`

Open a new terminal: the installer changed your PATH, and the one you have open doesn't know yet. Still nothing? Run `~/.local/bin/rb`. If that works, add `~/.local/bin` to your PATH.

## I ran `rb` and no window opened

It went into the background: look for its icon in your tray or menu bar. Run `rb` once more, or choose the window in the icon's menu.

## I get the terminal instead of the window

- Version 0.8.0 only has the terminal version. `rb --version` tells.
- Over ssh that is on purpose.
- On Linux the window needs Wayland. `echo $WAYLAND_DISPLAY` is empty where there is none.
- The `-musl` build has no window.

`rb --window` insists on the window, and says why it can't open.

## There is no tray icon on Linux

Something has to show it: KDE does, GNOME needs the AppIndicator extension, and waybar its `tray` module. "no session bus, so no tray" means rb was started outside your desktop session.

## The GPU is missing

For NVIDIA, `nvidia-smi` has to work on its own first. In a container the GPU has to be passed in.

## A process won't end

If its state is "waiting on I/O" the kernel won't let anyone end it until the disk or network answers. A zombie has ended already and waits for its parent to notice: end the parent. If it belongs to someone else you need administrator rights.

## The colours look wrong in the terminal

rb wants a terminal with 24-bit colour. In tmux, turn that on with `set -as terminal-features ",*:RGB"`. The theme `native` uses only your terminal's own colours. If `NO_COLOR` is set, rb honours it.

## Something else

[Open an issue](https://github.com/1ay1/rockbottom/issues) with the output of `rb --doctor`.
