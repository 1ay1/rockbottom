---
title: Processes
nav: Processes
group: using it
desc: Find it, see where it came from, and end, pause or slow it down.
---
{shot:window-processes|The process table with CPU and memory columns, trends and ports|the table, in the window}

## Filter

[[/]] and type. The same language works in the window, in the terminal and as `rb --filter='cpu:>5'`.

| Type | Matches |
|---|---|
| `chrome` | name or pid containing it |
| `user:ana` | the owner |
| `port:443` | a port it listens on |
| `cpu:>50` | percent of one core |
| `mem:>500m` | memory, with `k` `m` `g` `t` |
| `state:running` | also `sleeping` `blocked` `stopped` `zombie`, or the letter |
| `cmd:--release` | the command line |
| `pid:42` `name:rust` | just that field |
| `!helper` | not this; works before any of them |

Terms add up: `firefox cpu:>10 !user:ana` is Firefox, over 10%, not ana's. Comparisons are `>` `<` `>=` `<=` `=`, and a bare `cpu:20` means at least 20. Capitals don't matter.

## Sort

[[c]] CPU, [[m]] memory, [[i]] disk, [[n]] name, [[o]] port, and pid ([[p]] in the window, [[P]] in the terminal). [[R]] turns the order around. Or click a heading.

## Pin

[[*]] holds a process at the top while everything else re-sorts under it.

## The tree

[[t]] shows who started what. In the window each line is as thick and bright as the CPU used by everything that hangs from it, so the brightest line leads to the busiest process however deep it is. BRANCH adds up a process and all below it.

{shot:window-tree|The process tree in the window|follow the brightest line}

[[←]] and [[→]] fold, unfold and walk. [[-]] folds the quiet branches and [[+]] opens everything (in the terminal, [[=]] and [[+]]). With a filter, parents that don't match stay as dimmed context.

## End

| | In rb | On Linux and macOS | On Windows |
|---|---|---|---|
| [[x]] | ask it to finish | SIGTERM | close its windows |
| [[K]] | don't ask | SIGKILL | End task |
| [[X]] | all of that name | SIGTERM | close them all |

Ending always asks you first. The window's question lists what goes and how much memory that is, and warns when it would take your session or the system down. If a process ignores being asked, rb says so a few seconds later and offers to force it.

{shot:window-ask|The question before ending a process: what goes, and what it frees|it asks first}

In the window the buttons can act on just that process, on it and its children, on all of its name, or on the whole app.

## Pause, slow down, signal

- **Pause**: [[z]] in the window freezes a process where it stands, and again lets it go on. In the terminal, send STOP and CONT from [[l]].
- **Priority**: [[r]] makes it give way to others, or the reverse. Raising priority needs administrator rights on Linux and macOS.
- **Any signal**: [[l]] in the terminal, **Control** in a process's window.

## Several at once

In the window, tick the rows: [[Ctrl]]-click ([[⌘]] on a Mac) adds one, [[Shift]]-click a range, and [[Shift]] with the arrows does it without the mouse.

{shot:window-several|Several processes ticked, with a bar of what can be done to them|several}
