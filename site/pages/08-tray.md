---
title: Tray and menu bar
nav: Tray and menu bar
group: using it
desc: A small live icon that stays when the window is closed, and a panel behind it.
---
Next: The Linux tray and the Mac's menu-bar item come with the next release. The Windows icon is in 0.8.0; there a click opens the terminal version.

{shot:window-panel|The panel: verdict, four dials, the last hour, network, and the top apps|the panel on Linux, a click on the icon away}

`rb` starts it, and `rb` again opens the window. It stays when you close that. **Start at Login** (**Start with Windows**) in its menu has it there from the start. The icon shows the last seconds of CPU and only changes colour when the verdict says something is wrong. It never sends notifications.

## The panel, on Linux and macOS

Click the icon. The verdict, dials, the last minute or the last hour with who was busy in it, the network and the top apps. Anything you click opens in the window.

**What just happened?** Choose the hour and point at the spike: it names the time and the apps. The busiest moment is named without asking.

## Linux

- It shows wherever something shows tray icons: KDE, waybar and other bars, and GNOME with the AppIndicator extension.
- GNOME can't show the panel; there a click opens the window.
- `×` beside an app quits it, after asking. The other mouse button has more. Middle-click opens the window.
- `rb --tray-panel` opens and closes the panel, for a key binding. In sway, for example:

```config
bindsym $mod+m exec rb --tray-panel
```

- Three styles: CPU history, CPU and memory, or the logo.

## macOS

- Five styles: CPU history with a memory gauge, numbers, dials, network speed, or the logo.
- **What used my battery?** After two minutes unplugged, the battery card names the apps behind the drain since then, from the system's own energy counters. It covers their CPU work; the screen, the GPU and system processes are shown together as the rest. Apple silicon, macOS 13 or later.
- Right-click an app to quit or force quit it, or show it in Finder. Quitting lets it ask about unsaved work.
- It slows down in Low Power Mode, stops while the screen is off, and needs no permissions.

## Windows

- Point at it for health, CPU, RAM, GPU, network and the busiest process.
- Right-click for live readings, the busiest processes and **Memory hogs**, each with **End task**, **Open file location** and **Copy command line**.
- Three styles: CPU history with a memory gauge, CPU as a number, or CPU, memory and GPU meters.
- `rb --tui --no-tray` opens the terminal version without it. It uses about 0.5% of one core and 25 MB.
