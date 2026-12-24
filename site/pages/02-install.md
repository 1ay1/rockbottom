---
title: Installation
nav: Installation
group: getting started
desc: One line on Linux and macOS, one line on Windows. Run it again to update.
---
## Linux and macOS

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/rockbottom/master/install.sh | sh
```

It picks the build for your machine, checks its SHA-256, puts `rb` in `~/.local/bin`, and adds that directory to the startup files of Bash, zsh, fish and `sh`. Open a new terminal, then:

```sh
rb
```

## Windows

Windows 10 or newer, in PowerShell:

```powershell
irm https://github.com/1ay1/rockbottom/releases/latest/download/install.ps1 | iex
rb
```

The same check of the SHA-256, installed to `%LOCALAPPDATA%\Programs\rockbottom` and added to your Path. No administrator rights, and no Visual C++ redistributable.

## What there is a build for

| System | Processor | |
|---|---|---|
| Linux | x86_64, arm64 | any distribution |
| macOS | Apple silicon | an Intel Mac [builds from source](/build/) |
| Windows 10, 11 | x64 | runs under emulation on ARM |

Next: From the next release the Linux build has the window in it and needs glibc 2.28 or newer (Debian 10, Ubuntu 18.10, RHEL 8). Where that is missing, as on Alpine and NixOS, the same installer takes a fully static build without the window. The Linux build of 0.8.0 is fully static and runs anywhere.

## Installer options

```sh
curl -fsSL https://raw.githubusercontent.com/1ay1/rockbottom/master/install.sh | sudo sh -s -- --prefix /usr/local   # into /usr/local/bin
curl -fsSL https://raw.githubusercontent.com/1ay1/rockbottom/master/install.sh | sh -s -- --version 0.8.0       # this version
```

`install.ps1` has the same two, as `-Prefix` and `-Version`.

## By hand

The [release page](https://github.com/1ay1/rockbottom/releases/latest) has the plain binaries and a `SHA256SUMS`. Download the one for your system, make it executable, and put it anywhere on your PATH. There is nothing else to install.

## Update

Run the install line again.

## Uninstall

Turn off **Start at Login** (on Windows, **Start with Windows**) and quit the icon from its menu, if you use it. Then:

```sh
rm ~/.local/bin/rb
rm -r ~/.config/rockbottom   # your settings
```

If you ran `rb --install-app` on Linux, also delete `~/.local/share/applications/rockbottom.desktop`; on a Mac, drag Rockbottom.app to the Trash. On Windows, delete `%LOCALAPPDATA%\Programs\rockbottom` and `%APPDATA%\rockbottom`.
