---
title: What rockbottom is
nav: Introduction
group: getting started
desc: A system monitor that reads the numbers for you: one sentence says whether your computer is fine and, if it isn't, what is to blame.
---
`htop`, `btop` and Task Manager show you numbers and leave the reading to you. rockbottom, `rb` for short, does the reading. It looks at the same CPU, memory, disk, network and GPU, and puts its conclusion at the top:

{shot:term-main|rb in a terminal: the verdict on top, CPU, memory, network and disk panels, and the process list|the terminal version on a staged machine: the programs are stand-ins, the readings are real}

## Two faces, one program

- **[The window](/window/)**: dials, an hour of history, apps as tiles, a process tree. Everything can be clicked, and everything can be done from the keyboard.
- **[The terminal](/terminal/)**: the same readings and the same verdict in text, for ssh, servers and people who live there.

Both come in one binary, with an icon for the [tray or menu bar](/tray/). It has no runtime dependencies and no account, and it sends nothing anywhere.

Next: Version 0.8.0, which the installer gives you, is the terminal version, plus the tray icon on Windows. The window, the Mac's menu-bar item and the Linux tray are finished but not released yet. To have them today, [build from source](/build/); it is five commands.

## Where to go

| You want to | Read |
|---|---|
| get it running | [Installation](/install/) |
| know the few things worth knowing | [Five minutes with rb](/start/) |
| understand the sentence at the top | [The verdict](/verdict/) |
| find, end or pause a process | [Processes](/processes/) |
| look up a key | [Keys](/keys/) |
| know why a panel is empty | [Troubleshooting](/troubleshooting/) |

On this site, [[/]] searches, [[t]] puts it in one of rb's own themes, and [[?]] lists the keys.
