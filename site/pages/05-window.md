---
title: The window
nav: The window
group: using it
desc: Dials, an hour of history, apps as tiles, and a table you can act on.
---
Next: The window is not in 0.8.0. It comes with the next release; until then, [build from source](/build/).

{shot:window-overview|The Overview page: dials for CPU, memory, disk and GPU, the last hour, apps as tiles, the busiest processes, network and disk|Overview: where it opens}

## Opening it

`rb` starts in the background, as [the icon in your tray or menu bar](/tray/), and gives you your prompt back. Once it is running, `rb` opens the window, and so does the icon's menu; if that is open too, you go to it. Closing the window leaves the icon.

- **No tray here?** Then the first `rb` opens the window.
- **No window here?** Over ssh, without a screen, or if it won't open, you get [the terminal version](/terminal/).
- `rb --tui` is always the terminal version.

## The pages

[[1]] to [[9]] and [[0]] go to them, or click in the sidebar, which keeps every level in view.

- **Overview**: is it fine, and what is it doing.
- **Apps**: tiles sized by CPU or memory. A browser and its twenty helpers are one tile.
- **Processes**: the table and the tree. It has [a page of its own](/processes/).
- **CPU, Memory, Disks, Network, Graphics, Sensors**: each starts with what the numbers mean in a sentence, then shows everything: every core, swap and paging, drive health, open ports and connections, the GPU's engines, every temperature.
- **Users**: who is using the machine, and how much of it.

{shot:window-cpu|The CPU page: load over time, every core, load averages and temperature|CPU}

## What happened ten minutes ago

**Last hour** on the Overview remembers how busy the machine was and which apps were behind it. Point at a spike to see them; click to keep that moment. The hour lives in memory only and is never written to disk. If the [tray icon](/tray/) was running before you opened the window, its hour is already there.

Point at any other chart to read its value at that moment.

## One process

Click a row or a tile and it opens over the page, in four parts:

- **Overview**: CPU, memory and disk over time, its rank among all the others, threads, open files, when it started, its command line.
- **Family**: what started it and everything it started, added up.
- **Network**: the ports it listens on and who it's talking to.
- **Control**: priority, signals, and the details as text to copy.

{shot:window-window|A process opened over the page, with its trends and the buttons to end, force kill or pause it|one process, opened}

## All of a list

No list is cut short without a way to the rest. **Show all**, or [[A]], opens the whole of it: every process, app, connection, port, drive, sensor or user. Type to search, click a column to sort.

## From the keyboard

Nothing needs the mouse. [[Tab]] and [[Shift+Tab]] go round everything that can be pressed, with a ring to show where you are, and [[Enter]] or [[Space]] presses it. Rows belong to the arrows, so [[Tab]] skips the table. The [[Menu]] key, or [[Shift+F10]], opens the menu of the chosen process. [Every key](/keys/#the-window).

## Size, speed, looks

- [[Ctrl]] with [[+]] and [[-]] (on a Mac, [[⌘]]) changes the text size; [[0]] resets it.
- Any window size from 480×400 up works: smaller, it drops the least useful columns first.
- [[<]] and [[>]], or **Refresh** in the sidebar, set how often it samples, from every quarter second to every five. Faster costs more CPU, and the menu says how much.
- [[T]] opens the themes and [[F]] the fonts: [more](/themes/).

All of it is remembered.

## About

The About page is drawn from your machine: the hills are your cores' load coming toward you, and the sun burns with the total. Click the letters.

{shot:window-about|The About page: hills made of CPU load under a sun|About}
