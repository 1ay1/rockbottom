---
title: On Linux
nav: Linux
group: your system
desc: Wayland window, tray icon, terminal. One file, from Debian 10 to today.
---
Next: The window, the tray icon and `--install-app` come with the next release. 0.8.0 is the terminal version.

## The window

It needs Wayland. It draws with Vulkan, and on the CPU where there is none. Both are looked for when the window opens, so the same binary runs on a server without either, as the terminal version. Under X11 alone, you get the terminal version too.

- **Add it to your applications menu** with `rb --install-app`. Opened from there it goes straight to the window.
- **One window.** `rb` goes to the one that's open. Whether it may come to the front by itself is your compositor's decision.
- **Window rules** match the app id `rockbottom`.
- Where the desktop draws no title bar, as GNOME, rb has its own: drag the top strip, double-click it to fill the screen, resize by the edges.
- Your desktop's light or dark mode and its reduced motion are followed.

## The tray

KDE and most bars show it as it is; GNOME needs the AppIndicator extension. [All about it](/tray/#linux).

## What needs root

rb runs as you. Some things the kernel keeps from you:

- the disk use, open files and ports of **other people's processes**
- **SSD health**, on most systems
- ending or slowing processes that **aren't yours**

`sudo rb --tui` shows them.

## Laptops and throttling

rb reads the kernel's throttle counters and the clock limit in force, so a laptop that slows down at 70 °C is called out even though 70 doesn't look hot.

## Phones

On Android, in Termux, the terminal version uses Termux:API for the battery and Wi-Fi if you have it.
