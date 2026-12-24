---
title: Command line and settings
nav: Command line
group: reference
desc: Every option, and the file your settings are kept in.
---
## Everyday

```sh
rb                          # open it
rb --filter='port:3000'     # already filtered
rb --sort=mem --tree        # as a tree, by memory
rb --show=network           # the window, on a page
rb --theme=gruvbox          # in another theme, this once
rb --refresh=2000           # sample every two seconds
```

## All of it

This is `rb --help` of the current source, run when this page was built, on Linux:

```run rb --help
```

Next: 0.8.0 doesn't know the options of the window and `--tui`, and has `--tray` on Windows only.

## In scripts

`--selfcheck` runs the real collectors, checks that what they say is sane, and exits with an error if not. `--doctor` always exits with 0. An option rb doesn't understand exits with an error, and `--help` doesn't.

## Settings

rb remembers how you left it, in a plain text file you can edit while it isn't running:

| | |
|---|---|
| Linux, macOS | `~/.config/rockbottom/config`, or under `$XDG_CONFIG_HOME` |
| Windows | `%APPDATA%\rockbottom\config` |

```config
sort=cpu            # cpu mem io pid name port
sort_desc=1         # biggest first
tree=0              # 1 for the tree
refresh_ms=1000     # 250 to 5000
filter=             # one to start with
theme=native
```

An option on the command line wins over the file, for that run. The window keeps its own theme, text size, refresh and fonts beside it, in `gui-theme`. `rb --no-config` leaves the terminal version's file unread and unwritten; to start over, delete the directory.
